#include "EarthSurfaceStream.hpp"
#include "EarthParallel.hpp"
#include "EarthIslands.hpp"
#include <Poseidon/Foundation/Algorithms/Sha256.hpp>
#include <cjson/cJSON.h>
#include <stb_image.h>
#include <stb_image_resize2.h>
#include <algorithm>
#include <future>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <stdexcept>

namespace Poseidon {
namespace {
constexpr double South=49.60,West=6.12,North=49.62,East=6.14;
double Fade(double d,double width) {const double t=std::clamp(d/width,0.0,1.0);return t*t*(3-2*t);}
std::vector<uint8_t> Read(const std::filesystem::path& path,size_t max) {
    std::ifstream file(path,std::ios::binary|std::ios::ate);
    if(!file)throw std::runtime_error("prepared surface cache missing");
    const auto n=file.tellg();if(n<=0 || uint64_t(n)>max)throw std::runtime_error("surface cache exceeds byte bound");
    std::vector<uint8_t> result(static_cast<size_t>(n));file.seekg(0);
    if(!file.read(reinterpret_cast<char*>(result.data()),n))throw std::runtime_error("surface cache read failed");return result;
}
using Pixels=std::unique_ptr<stbi_uc,decltype(&stbi_image_free)>;
Pixels Decode(const std::vector<uint8_t>& bytes,int& width,int& height,bool ortho) {
    int channels=0;
    if(bytes.size()<3 || bytes[0]!=0xff || bytes[1]!=0xd8 ||
       !stbi_info_from_memory(bytes.data(),int(bytes.size()),&width,&height,&channels) ||
       width<=0 || height<=0 || (ortho ? (width>4096 || height>4096) : (width>5400 || height>2700)))
        throw std::runtime_error("invalid bounded surface JPEG dimensions");
    Pixels pixels(stbi_load_from_memory(bytes.data(),int(bytes.size()),&width,&height,&channels,4),stbi_image_free);
    if(!pixels)throw std::runtime_error("surface JPEG decode failed");return pixels;
}
const char* Text(const cJSON* root,const char* name) {
    auto* p=cJSON_GetObjectItemCaseSensitive(root,name);return cJSON_IsString(p)?p->valuestring:"";
}
double Number(const cJSON* root,const char* name) {
    auto* p=cJSON_GetObjectItemCaseSensitive(root,name);return cJSON_IsNumber(p)?p->valuedouble:NAN;
}
void FeatherNoData(stbi_uc* pixels,int width,int height) {
    // JPEG WMS exports have a white background outside national coverage.
    // Only white connected to the image edge is missing data: white roofs in
    // the interior remain imagery. Reuse alpha as flood-fill visitation.
    std::vector<uint32_t> queue;
    const auto add=[&](uint32_t i) {auto* p=pixels+size_t(i)*4;if(p[3] && p[0]>=250 && p[1]>=250 && p[2]>=250){p[3]=0;queue.push_back(i);}};
    for(int x=0;x<width;++x){add(x);add((height-1)*width+x);}
    for(int y=0;y<height;++y){add(y*width);add(y*width+width-1);}
    for(size_t next=0;next<queue.size();++next) {
        const uint32_t i=queue[next];const int x=i%width,y=i/width;
        if(x)add(i-1);if(x+1<width)add(i+1);if(y)add(i-width);if(y+1<height)add(i+width);
    }
    if(queue.empty())return;
    std::vector<uint32_t>().swap(queue);
    std::vector<uint8_t> distance(size_t(width)*height);
    for(size_t i=0;i<distance.size();++i)distance[i]=pixels[i*4+3]?64:0;
    for(int y=0;y<height;++y)for(int x=0;x<width;++x){auto& d=distance[size_t(y)*width+x];if(x)d=std::min<int>(d,distance[size_t(y)*width+x-1]+1);if(y)d=std::min<int>(d,distance[size_t(y-1)*width+x]+1);}
    for(int y=height-1;y>=0;--y)for(int x=width-1;x>=0;--x){auto& d=distance[size_t(y)*width+x];if(x+1<width)d=std::min<int>(d,distance[size_t(y)*width+x+1]+1);if(y+1<height)d=std::min<int>(d,distance[size_t(y+1)*width+x]+1);}
    for(size_t i=0;i<distance.size();++i)pixels[i*4+3]=uint8_t(std::lround(255*Fade(distance[i],32)));
}
EarthSurfaceStream::SourceView Validate(const std::vector<uint8_t>& bytes,const std::vector<uint8_t>& receipt) {
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> root(cJSON_ParseWithLength(reinterpret_cast<const char*>(receipt.data()),receipt.size()),cJSON_Delete);
    if(!root || std::string(Text(root.get(),"licence"))!="CC0-1.0" ||
       std::string(Text(root.get(),"layer"))!="ortho_2023" ||
       std::string(Text(root.get(),"provider"))!="Administration du cadastre et de la topographie (ACT)" ||
       !(Number(root.get(),"south")>=49 && Number(root.get(),"north")<=51 && Number(root.get(),"north")>Number(root.get(),"south")) ||
       !(Number(root.get(),"west")>=5 && Number(root.get(),"east")<=7 && Number(root.get(),"east")>Number(root.get(),"west")) ||
       !(Number(root.get(),"width")>=2 && Number(root.get(),"width")<=4096) ||
       !(Number(root.get(),"height")>=2 && Number(root.get(),"height")<=4096) ||
       Number(root.get(),"bytes")!=double(bytes.size()) ||
       std::string(Text(root.get(),"sha256"))!=Foundation::Sha256::Of(bytes.data(),bytes.size()))
        throw std::runtime_error("surface receipt/hash/bounds mismatch");
    EarthSurfaceStream::SourceView result;
    result.south=Number(root.get(),"south");result.west=Number(root.get(),"west");
    result.north=Number(root.get(),"north");result.east=Number(root.get(),"east");
    result.image.width=int(Number(root.get(),"width"));result.image.height=int(Number(root.get(),"height"));
    const double metres=Earth::Radius*Earth::Pi/180;
    result.featherMetres=std::clamp(.1*metres*std::min(result.north-result.south,
        (result.east-result.west)*std::cos(.5*(result.south+result.north)*Earth::Pi/180)),100.0,5000.0);
    return result;
}
}
Earth::Pixel EarthSurfaceStream::LocalUv(const Window& w,double x,double z) {return {(x-w.x)/w.span,1-(z-w.z)/w.span};}
Earth::Pixel EarthSurfaceStream::NearUv(Earth::Pixel uv) {
    const auto warp=[](double value){const double q=2*value-1;return .5+.5*q/(.25+.75*std::abs(q));};
    return {warp(uv.x),warp(uv.y)};
}
Earth::Pixel EarthSurfaceStream::NearPoint(const Window& w,double u,double v) {
    const auto inverse=[](double value){const double q=2*value-1;return .5+.5*.25*q/(1-.75*std::abs(q));};
    return {w.x+w.span*inverse(u),w.z+w.span*(1-inverse(v))};
}
double EarthSurfaceStream::OrthoWeight(const Window& w,double x,double z) {
    if(!std::isfinite(w.span)||w.span<=0)return 0;
    const auto c=Earth::FromLocal(w.latitude,w.longitude,x,z);
    if(c.latitude<South || c.latitude>North || c.longitude<West || c.longitude>East)return 0;
    const double metres=Earth::Radius*Earth::Pi/180.0;
    const double edge=std::min({(c.latitude-South)*metres,(North-c.latitude)*metres,
        (c.longitude-West)*metres*std::cos(c.latitude*Earth::Pi/180.0),
        (East-c.longitude)*metres*std::cos(c.latitude*Earth::Pi/180.0)});
    const double windowEdge=std::min({x-w.x,double(w.x+w.span)-x,z-w.z,double(w.z+w.span)-z});
    return Fade(edge,75)*Fade(windowEdge,200);
}
std::array<double,4> EarthSurfaceStream::Sample(ImageView im,double u,double v,bool repeatU) {
    std::array<double,4> out{};
    if(!im.pixels || im.width<=0 || im.height<=0)return out;
    if(repeatU)u-=std::floor(u);else u=std::clamp(u,0.0,1.0);
    v=std::clamp(v,0.0,1.0);
    const double fx=u*im.width-.5,fy=v*im.height-.5;
    const int ix=int(std::floor(fx)),iy=int(std::floor(fy));
    for(int y=0;y<2;++y)for(int x=0;x<2;++x) {
        const int px=repeatU?((ix+x)%im.width+im.width)%im.width:std::clamp(ix+x,0,im.width-1);
        const int py=std::clamp(iy+y,0,im.height-1);
        const double weight=(x?fx-ix:1-(fx-ix))*(y?fy-iy:1-(fy-iy));
        for(int c=0;c<4;++c)out[c]+=im.pixels[(size_t(py)*im.width+px)*4+c]*weight;
    }
    return out;
}
EarthSurfaceStream::Atlas EarthSurfaceStream::Build(const Window& w,ImageView nasa,ImageView ortho,int size,const std::function<bool()>& cancelled) {
    Atlas result;result.window=w;
    if(!nasa.pixels || !ortho.pixels || size<2 || size>AtlasSize || !std::isfinite(w.latitude) ||
       std::abs(w.latitude)>84 || !std::isfinite(w.longitude) || !std::isfinite(w.span) || w.span<=0 ||
       !std::isfinite(w.x) || !std::isfinite(w.z)) {result.error="invalid surface source/window";return result;}
    // Outside this explicitly prepared cell, preserve the existing NASA draw
    // without allocating or filling a 16 MiB atlas on every rolling window.
    if(!Earth::GeographicBoundsOverlap({w.latitude,w.longitude},South,West,North,East,w.x,w.z,w.span))return result;
    result.pixels.resize(size_t(size)*size*4);
    for(int row=0;row<size;++row) {
        if(cancelled && cancelled()){result.pixels.clear();result.error="superseded";return result;}
        for(int col=0;col<size;++col) {
            const double x=w.x+(col+.5)*w.span/size,z=w.z+(size-row-.5)*w.span/size;
            const auto uv=Earth::OverviewUv(w.latitude,w.longitude,x,z);
            auto color=Sample(nasa,uv.x,uv.y,true);
            const double blend=OrthoWeight(w,x,z);
            if(blend>0) {
                result.cellPresent=true;const auto c=Earth::FromLocal(w.latitude,w.longitude,x,z);
                const auto local=Sample(ortho,(c.longitude-West)/(East-West),(North-c.latitude)/(North-South),false);
                for(int channel=0;channel<3;++channel)color[channel]=color[channel]*(1-blend)+local[channel]*blend;
            }
            for(int c=0;c<3;++c)result.pixels[(size_t(row)*size+col)*4+c]=uint8_t(std::clamp(std::lround(color[c]),0l,255l));
            result.pixels[(size_t(row)*size+col)*4+3]=255;
        }
    }
    return result;
}
EarthSurfaceStream::Window EarthSurfaceStream::FarWindow(const Window& w) {
    auto far=w;const float radius=std::max(w.horizonRadius,w.span);
    far.x=w.x+w.span*.5f-radius;far.z=w.z+w.span*.5f-radius;far.span=2*radius;return far;
}
double EarthSurfaceStream::FarWarpK(const Window& w) {
    return std::clamp(double(FarWindow(w).span)/std::max(1.0,double(w.span)),1.0,4000.0);
}
Earth::Pixel EarthSurfaceStream::FarUv(const Window& w,double x,double z) {
    const double k=FarWarpK(w),norm=std::log1p(k);
    const auto warp=[&](double q){return std::copysign(std::log1p(k*std::abs(q))/norm,q);};
    const auto l=LocalUv(FarWindow(w),x,z);
    return {.5+.5*warp(2*l.x-1),.5+.5*warp(2*l.y-1)};
}
Earth::Pixel EarthSurfaceStream::FarPoint(const Window& w,double u,double v) {
    const double k=FarWarpK(w),norm=std::log1p(k);
    const auto unwarp=[&](double q){return std::copysign(std::expm1(std::abs(q)*norm)/k,q);};
    const auto f=FarWindow(w);
    const double lu=.5+.5*unwarp(2*u-1),lv=.5+.5*unwarp(2*v-1);
    return {f.x+f.span*lu,f.z+f.span*(1-lv)};
}
EarthSurfaceStream::Atlas EarthSurfaceStream::BuildRegional(const Window& w,ImageView nasa,
    const std::vector<SourceView>& sources,int size,const std::function<bool()>& cancelled,int farSize) {
    if(farSize<=0)farSize=size;
    Atlas result;result.window=w;
    if(!nasa.pixels || size<2 || size>AtlasSize || !std::isfinite(w.latitude) || std::abs(w.latitude)>84 ||
       !std::isfinite(w.longitude) || !std::isfinite(w.x) || !std::isfinite(w.z) ||
       !std::isfinite(w.span) || w.span<=0 || !std::isfinite(w.horizonRadius) || sources.size()>12) {
        result.error="invalid regional source/window";return result;
    }
    const auto far=FarWindow(w);const double metres=Earth::Radius*Earth::Pi/180;
    bool intersects=false;
    for(const auto& s:sources) {
        if(!s.image.pixels || s.image.width<1 || s.image.height<1 || !(s.north>s.south) || !(s.east>s.west) ||
           !std::isfinite(s.featherMetres) || s.featherMetres<=0) {result.error="invalid regional source/window";return result;}
        intersects|=Earth::GeographicBoundsOverlap({w.latitude,w.longitude},s.south,s.west,s.north,s.east,
            far.x,far.z,far.span);
    }
    if(!intersects)return result; // No allocation for an unrelated part of Earth.
    auto colorAt=[&](double x,double z) {
        const auto uv=Earth::OverviewUv(w.latitude,w.longitude,x,z);
        auto color=Sample(nasa,uv.x,uv.y,true);
        const auto c=Earth::FromLocal(w.latitude,w.longitude,x,z);
        for(const auto& s:sources) {
            if(c.latitude<s.south || c.latitude>s.north || c.longitude<s.west || c.longitude>s.east)continue;
            const double edge=metres*std::min({c.latitude-s.south,s.north-c.latitude,
                (c.longitude-s.west)*std::cos(c.latitude*Earth::Pi/180),
                (s.east-c.longitude)*std::cos(c.latitude*Earth::Pi/180)});
            const auto local=Sample(s.image,(c.longitude-s.west)/(s.east-s.west),(s.north-c.latitude)/(s.north-s.south),false);
            const double blend=Fade(edge,s.featherMetres)*local[3]/255;
            for(int k=0;k<3;++k)color[k]=color[k]*(1-blend)+local[k]*blend;
        }
        return color;
    };
    const auto store=[&](std::vector<uint8_t>& pixels,int row,int col,const std::array<double,4>& color) {
        const size_t index=(size_t(row)*size+col)*4;
        for(int k=0;k<3;++k)pixels[index+k]=uint8_t(std::clamp(std::lround(color[k]),0l,255l));pixels[index+3]=255;
    };
    const auto storeFar=[&](int row,int col,const std::array<double,4>& color) {
        const size_t index=(size_t(row)*farSize+col)*4;
        for(int k=0;k<3;++k)result.farPixels[index+k]=uint8_t(std::clamp(std::lround(color[k]),0l,255l));result.farPixels[index+3]=255;
    };
    result.farSize=farSize;
    result.farPixels.resize(size_t(farSize)*farSize*4);
    // A band of rows per core (EarthParallel.hpp): every texel is independent of the others.
    const bool farDone=EarthParallel::Rows(farSize,[&](int row) {
        for(int col=0;col<farSize;++col) {
            const auto p=FarPoint(w,(col+.5)/farSize,(row+.5)/farSize);
            storeFar(row,col,colorAt(p.x,p.y));
        }
    },cancelled);
    if(!farDone){result.farPixels.clear();result.error="superseded";return result;}
    result.pixels.resize(size_t(size)*size*4);
    const bool nearDone=EarthParallel::Rows(size,[&](int row) {
        for(int col=0;col<size;++col) {
            const auto point=NearPoint(w,(col+.5)/size,(row+.5)/size);
            // Clamp sampling exposes the outermost texel at the exact mesh
            // boundary. Pin that row/column to the same far-atlas coordinate.
            const double x=col==0?w.x:col+1==size?double(w.x)+w.span:point.x;
            const double z=row==0?double(w.z)+w.span:row+1==size?w.z:point.y;
            const auto uv=FarUv(w,x,z);
            auto base=Sample({result.farPixels.data(),farSize,farSize},uv.x,uv.y,false);
            const auto local=colorAt(x,z);
            // Both sides of the near/far geometry boundary sample the very same
            // far atlas. Detail increases smoothly toward the near interior.
            const double blend=Fade(std::min({x-w.x,double(w.x+w.span)-x,z-w.z,double(w.z+w.span)-z}),200);
            for(int k=0;k<3;++k)base[k]=base[k]*(1-blend)+local[k]*blend;
            store(result.pixels,row,col,base);
        }
    },cancelled);
    if(!nearDone){result.pixels.clear();result.farPixels.clear();result.error="superseded";return result;}
    result.cellPresent=true;return result;
}
EarthSurfaceStream::EarthSurfaceStream(std::filesystem::path cache,std::filesystem::path overview):
    _cache(std::move(cache)),_overview(std::move(overview)) {
    _tiles=std::make_unique<EarthImageryTiles>(_cache,EarthProviders::Load(_cache).Imagery(),"window atlas");
    if(!_tiles->Enabled())_tiles.reset();
    _worker=std::thread(&EarthSurfaceStream::Run,this);
}
EarthSurfaceStream::~EarthSurfaceStream(){_stop=true;++_version;_wake.notify_one();_worker.join();}
void EarthSurfaceStream::Request(const EarthTerrainStream::Patch& p) {
    std::lock_guard lock(_mutex);
    if(_requested && _window.generation==p.generation && _window.revision==p.originRevision)return;
    _window={p.originLatitude,p.originLongitude,p.x,p.z,256*p.gridMetres,p.originRevision,p.generation,p.horizonRadius};
    // What the worker's derivations need of the patch (Derive): where it is and its heights.
    auto slim=std::make_shared<EarthTerrainStream::Patch>();
    slim->x=p.x;slim->z=p.z;slim->latitude=p.latitude;slim->longitude=p.longitude;
    slim->originLatitude=p.originLatitude;slim->originLongitude=p.originLongitude;
    slim->generation=p.generation;slim->originRevision=p.originRevision;
    slim->downloads=0;slim->cacheHits=0;slim->seconds=0;
    slim->heights=p.heights;slim->gridMetres=p.gridMetres;slim->sourceZoom=p.sourceZoom;
    slim->horizonRadius=p.horizonRadius;slim->horizonZoom=p.horizonZoom;
    _patch=std::move(slim);
    _requested=true;_pending=true;_ready.reset();++_version;_wake.notify_one();
}
void EarthSurfaceStream::Prefetch(const std::vector<Window>& windows) {
    // POSEIDON_EARTH_IMAGERY_PREFETCH=0 turns prefetching off, for A/B.
    static const bool on=[]{const char* v=std::getenv("POSEIDON_EARTH_IMAGERY_PREFETCH");return !(v && std::string(v)=="0");}();
    if(!on)return;
    std::lock_guard lock(_mutex);
    const auto same=[](const Window& a,const Window& b){
        return a.x==b.x && a.z==b.z && a.span==b.span && a.revision==b.revision && a.horizonRadius==b.horizonRadius;};
    if(windows.size()==_prefetch.size() && std::equal(windows.begin(),windows.end(),_prefetch.begin(),same))return;
    _prefetch=windows;_prefetchPending=!windows.empty();++_prefetchSerial;
    if(_prefetchPending)_wake.notify_one();
}
void EarthSurfaceStream::Relocate(){
    std::lock_guard lock(_mutex);++_version;_pending=false;_requested=false;_ready.reset();
    // A prediction in the old frame means nothing now; the next one counts as new even if it matches.
    _prefetch.clear();_prefetchPending=false;++_prefetchSerial;
}
std::unique_ptr<EarthSurfaceStream::Atlas> EarthSurfaceStream::TakeReady(){std::lock_guard lock(_mutex);return std::move(_ready);}
namespace {
// Appends the box-filtered mip chain of a square RGBA8 image to it (what WGR_TEXTURE_GEN_MIPS did on the
// main thread, ~100 ms for the two atlases); returns the number of levels.
int AppendMips(std::vector<uint8_t>& pixels,int size) {
    if(size<1 || pixels.size()<size_t(size)*size*4)return 1;
    size_t total=0;int levels=0;
    for(int s=size;;s=std::max(s/2,1)){total+=size_t(s)*s*4;++levels;if(s==1)break;}
    pixels.resize(total);
    size_t src=0;int s=size;
    while(s>1) {
        const int d=std::max(s/2,1);
        const size_t dst=src+size_t(s)*s*4;
        uint8_t* out=pixels.data()+dst;const uint8_t* in=pixels.data()+src;
        EarthParallel::Rows(d,[&](int y){
            for(int x=0;x<d;++x)for(int c=0;c<4;++c) {
                const int sx=std::min(2*x+1,s-1),sy=std::min(2*y+1,s-1);
                const unsigned v=in[(size_t(2*y)*s+2*x)*4+c]+in[(size_t(2*y)*s+sx)*4+c]+in[(size_t(sy)*s+2*x)*4+c]+in[(size_t(sy)*s+sx)*4+c];
                out[(size_t(y)*d+x)*4+c]=uint8_t((v+2)/4);
            }
        });
        src=dst;s=d;
    }
    return levels;
}
}
void EarthSurfaceStream::Run() {
    std::vector<uint8_t> nasa;std::vector<Pixels> images;std::vector<SourceView> sources;
    std::string sourceError;bool loaded=false;
    // Where a window's provider imagery comes from: its bounds in degrees, and the nested rings, coarse to
    // fine, each at the resolution the warped far atlas has there (then the near window itself).
    const auto boundsOf=[](const Window& w,double& s,double& wst,double& n,double& e) {
        s=90;wst=180;n=-90;e=-180;
        for(int i=0;i<3;++i)for(int j=0;j<3;++j) {
            const auto c=Earth::FromLocal(w.latitude,w.longitude,w.x+w.span*.5*i,w.z+w.span*.5*j);
            s=std::min(s,c.latitude);n=std::max(n,c.latitude);wst=std::min(wst,c.longitude);e=std::max(e,c.longitude);
        }
    };
    // The prepared regional images (the Luxembourg caches, the OFP islands) that touch this window's
    // streamed ground. Only these take source slots: counting all of them everywhere left Paris with two
    // fewer provider rings, and the band just outside the near window fell back to the coarse far ring.
    const auto preparedFor=[&](const Window& window) {
        const auto far=FarWindow(window);
        std::vector<SourceView> touching;
        for(const auto& s:sources)
            if(Earth::GeographicBoundsOverlap({window.latitude,window.longitude},s.south,s.west,s.north,s.east,far.x,far.z,far.span))
                touching.push_back(s);
        return touching;
    };
    const auto ringsOf=[&](const Window& window) {
        const auto farWindow=FarWindow(window);
        const double cx=window.x+window.span*.5,cz=window.z+window.span*.5;
        std::vector<Window> rings{farWindow};
        for(double s=farWindow.span/4;s>window.span*1.5;s/=4) {
            Window r=window;r.span=float(s);r.x=float(cx-s*.5);r.z=float(cz-s*.5);rings.push_back(r);
        }
        // At most 10 sources in all (rings, near, centre, prepared): drop the coarsest inner rings first
        // (the far ring stays).
        const size_t prepared=preparedFor(window).size();
        while(rings.size()+2+prepared>10 && rings.size()>1)rings.erase(rings.begin()+1);
        return rings;
    };
    const auto nearMetresPerPixel=[](const Window& w){return w.span/(AtlasSize*4.0);};
    // Everything the main thread would otherwise do with a fresh atlas: its mip chains and, for a window's
    // final atlas, the derived data (canopy trees). The main thread then only hands bytes to the GPU.
    const auto finish=[&](Atlas& atlas,bool final) {
        if(!atlas.error.empty() || !atlas.cellPresent)return;
        atlas.mipLevels=AppendMips(atlas.pixels,AtlasSize);
        if(atlas.farSize>0)atlas.farMipLevels=AppendMips(atlas.farPixels,atlas.farSize);
        atlas.final=final;
        if(!final)return;
        Derive derive;std::shared_ptr<const EarthTerrainStream::Patch> patch;
        {std::lock_guard lock(_mutex);derive=_derive;patch=_patch;}
        if(derive && patch && patch->generation==atlas.window.generation && patch->originRevision==atlas.window.revision)
            atlas.derived=derive(*patch,atlas.window,atlas.pixels);
    };
    // The near atlas is warped ~4x denser at its centre (NearUv), finer than the whole window can be
    // fetched within its 256 tiles (zoom 16 over the 6.4 km window: ~2.4 m a pixel against ~0.8 m the atlas
    // shows there). The middle quarter of the window at the atlas centre's own resolution (zoom 18, ~121
    // tiles) is laid on top: sharper ground where the camera is.
    const auto centreOf=[](const Window& w){
        Window c=w;c.span=w.span*.25f;c.x=w.x+w.span*.375f;c.z=w.z+w.span*.375f;return c;};
    // Coarse before sharp: the window at the zoom that fits 16 tiles (two levels coarser than the near
    // window's). POSEIDON_EARTH_IMAGERY_PREVIEW=0 turns it off, for A/B.
    static const bool previewOn=[]{const char* v=std::getenv("POSEIDON_EARTH_IMAGERY_PREVIEW");return !(v && std::string(v)=="0");}();
    // Idle time: fetch the windows the camera is about to need (Prefetch), nearest ground first. A Request
    // (or a newer prediction) cancels it; what already arrived stays in memory and on disk.
    std::vector<std::tuple<double,double,float,uint64_t,float>> prefetched; // windows done, most recent last
    // The origin revision that has had a final atlas on screen. From then on an interim atlas (cached first
    // pass with holes, coarse preview, streaming update) is not published: it is blurrier than the final
    // one already showing, and every window re-centre or altitude-band change swapped the sharp imagery
    // for blurry and back (owner: "the high resolution images are hidden behind the low resolution ones",
    // "it flickers between low and high resolution"). The sharp one stays until the next final is ready --
    // while it still covers the ground: once the window has moved on by a quarter of the final atlas's span
    // (flying forward), the camera is leaving that atlas, and holding the new window's cached atlas back for
    // the network pass (~6 s) left the ground ahead on the blurry rings (owner: "an already loaded satellite
    // image vanishes when I move a bit forward").
    Window finalWindow;bool hasFinal=false;
    const auto finalCovers=[&](const Window& w) {
        return hasFinal && finalWindow.revision==w.revision &&
               std::hypot(double(w.x)-finalWindow.x,double(w.z)-finalWindow.z)<.25*finalWindow.span;
    };
    const auto markFinal=[&](const Window& w){finalWindow=w;hasFinal=true;};
    const auto runPrefetch=[&](const std::vector<Window>& windows,uint64_t version,uint64_t serial) {
        const auto cancelled=[&]{return _stop.load() || _version!=version || _prefetchSerial!=serial;};
        // Imagery keeps the two signals apart. Only shutdown may kill a transfer that already has bytes on
        // the wire: a tile is keyed by z/x/y, so it stays valid for the window that superseded it, and
        // throwing it away means fetching it again later having cached nothing.
        const FetchSignals imagery{[this]{return _stop.load();},[&]{return _version!=version || _prefetchSerial!=serial;}};
        unsigned downloads=0;
        const auto start=std::chrono::steady_clock::now();
        for(const auto& w:windows) {
            const auto key=std::make_tuple(double(w.x),double(w.z),w.span,w.revision,w.horizonRadius);
            if(std::find(prefetched.begin(),prefetched.end(),key)!=prefetched.end())continue;
            double s,wst,n,e;boundsOf(w,s,wst,n,e);
            if(previewOn)downloads+=_tiles->Prefetch(s,wst,n,e,nearMetresPerPixel(w),16,imagery);
            downloads+=_tiles->Prefetch(s,wst,n,e,nearMetresPerPixel(w),256,imagery);
            {double cs,cw,cn,ce;boundsOf(centreOf(w),cs,cw,cn,ce);downloads+=_tiles->Prefetch(cs,cw,cn,ce,nearMetresPerPixel(w),256,imagery);}
            const auto rings=ringsOf(w);
            for(size_t i=rings.size();i-- > 0 && !cancelled();) {
                double rs,rw,rn,re;boundsOf(rings[i],rs,rw,rn,re);
                downloads+=_tiles->Prefetch(rs,rw,rn,re,rings[i].span/2048.0,i?96:64,imagery);
            }
            if(cancelled())break;
            prefetched.push_back(key);
            if(prefetched.size()>16)prefetched.erase(prefetched.begin());
        }
        if(downloads>0)
            std::fprintf(stderr,"Earth imagery prefetch: %u tiles in %.2f s%s\n",downloads,
                std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count(),cancelled()?" (cut short)":"");
    };
    while(!_stop) {
        Window window;uint64_t version;
        std::vector<Window> ahead;uint64_t serial=0;bool prefetchOnly=false;
        {std::unique_lock lock(_mutex);_wake.wait(lock,[&]{return _stop || _pending || _prefetchPending;});if(_stop)return;
         if(_pending){window=_window;version=_version;_pending=false;}
         else{ahead=_prefetch;serial=_prefetchSerial;version=_version;_prefetchPending=false;prefetchOnly=true;}}
        if(prefetchOnly) {
            try{if(_tiles)runPrefetch(ahead,version,serial);}catch(const std::exception& e){std::fprintf(stderr,"Earth imagery prefetch: %s\n",e.what());}
            continue;
        }
        auto result=std::make_unique<Atlas>();result->window=window;
        bool finished=false; // published already; nothing left to publish for this window
        try {
            if(!loaded) {
                loaded=true;
                // Match the globe's existing 4096x2048 resize exactly. Direct
                // stb ownership avoids a second 56 MiB original-image copy.
                {auto bytes=Read(_overview,MaxOverviewBytes);int w=0,h=0;auto pixels=Decode(bytes,w,h,false);
                 nasa.resize(4096*2048*4);stbir_resize_uint8_linear(pixels.get(),w,h,w*4,nasa.data(),4096,2048,4096*4,STBIR_RGBA);}
                // Explicit prepared pyramid, coarse to fine. No runtime HTTP,
                // directory crawling, or unbounded decoded-source allocation.
                size_t decoded=0;
                for(const char* name:{"lux-context-2023","lux-district-2023","lux-ortho-2023"}) {
                    const auto path=_cache/"surface"/(std::string(name)+".jpg");
                    if(!std::filesystem::exists(path))continue;
                    auto bytes=Read(path,16*1024*1024);
                    auto source=Validate(bytes,Read(_cache/"surface"/(std::string(name)+".json"),16384));
                    const size_t count=size_t(source.image.width)*source.image.height*4;
                    if(decoded+count>256*1024*1024)throw std::runtime_error("surface decoded-source budget exceeded");
                    int width=0,height=0;auto pixels=Decode(bytes,width,height,true);
                    if(width!=source.image.width || height!=source.image.height)throw std::runtime_error("surface receipt/hash/bounds mismatch");
                    FeatherNoData(pixels.get(),width,height);
                    decoded+=count;source.image.pixels=pixels.get();sources.push_back(source);images.push_back(std::move(pixels));
                }
                // OFP islands placed into the ocean (EarthIslands, scripts/Prepare-EarthIsland.py): their ground
                // image on top of the provider imagery, feathered over 100 m at its edge (which is open water).
                for(const auto& island:EarthIslands::All()) {
                    try {
                        auto bytes=Read(island.image,32*1024*1024);
                        SourceView source;int width=0,height=0;
                        auto pixels=Decode(bytes,width,height,true);
                        const size_t count=size_t(width)*height*4;
                        if(decoded+count>256*1024*1024)throw std::runtime_error("surface decoded-source budget exceeded");
                        source.image={pixels.get(),width,height};
                        source.south=island.south;source.west=island.west;source.north=island.north;source.east=island.east;
                        source.featherMetres=100;
                        decoded+=count;sources.push_back(source);images.push_back(std::move(pixels));
                    } catch(const std::exception& e) {
                        std::fprintf(stderr,"Earth island %s image skipped: %s\n",island.name.c_str(),e.what());
                    }
                }
                if(sources.empty() && !_tiles)throw std::runtime_error("prepared surface cache missing");
            }
            if(!sourceError.empty())throw std::runtime_error(sourceError);
            const auto cancelled=[&]{return _stop.load() || _version!=version;};
            const FetchSignals imagery{[this]{return _stop.load();},[&]{return _version!=version;}};
            const auto prepared=preparedFor(window);
            // Two passes when a provider streams imagery: first only what is already on disk, published at
            // once (the ground is never left on the coarse globe while downloads run), then the network.
            const auto requested=std::chrono::steady_clock::now();
            const auto since=[&](std::chrono::steady_clock::time_point t){return std::chrono::duration<double>(std::chrono::steady_clock::now()-t).count();};
            char timing[160];
            for(int pass=_tiles?0:1;pass<2;++pass) {
                const bool network=pass==1;
                const auto passStart=std::chrono::steady_clock::now();
                double gatherSeconds=0;
                auto attempt=std::make_unique<Atlas>();attempt->window=window;
                // Provider imagery first (coarse far, then fine near); prepared caches stay on top.
                std::vector<SourceView> frame;
                std::vector<EarthImageryTiles::Mosaic> mosaics;
                unsigned found=0;
                if(_tiles) {
                    const auto& bounds=boundsOf;
                    bool fetch=network;
                    const auto add=[&](const Window& w,double metresPerPixel,int size,unsigned tiles,EarthImageryTiles::Mosaic& m,
                                       bool outermost=false,bool ring=false) {
                        double s,wst,n,e;bounds(w,s,wst,n,e);
                        if(!_tiles->Build(s,wst,n,e,metresPerPixel,size,tiles,m,imagery,fetch))return;
                        found+=m.tiles-m.failures;
                        SourceView v;v.image={m.pixels.data(),m.width,m.height};
                        v.south=m.south;v.west=m.west;v.north=m.north;v.east=m.east;
                        // The outermost ring is the edge of the streamed ground: beyond it is the globe image.
                        // A 5 km feather there was a hard rectangle (and a cyan provider sea against a navy
                        // globe sea) seen from altitude; fade it out over its outer quarter instead.
                        // Inner rings feather over a tenth of their span (was 2%, at most 5 km): the zoom levels
                        // differ in colour, and a hard ring edge read as a square seam from altitude. The near
                        // window keeps its own narrow feather, so the ground around the camera is unchanged.
                        v.featherMetres=outermost ? .25*w.span : ring ? std::max(.1*w.span,50.0) :
                            std::clamp(.02*w.span,50.0,5000.0);
                        frame.push_back(v);
                    };
                    // Nested rings, coarse to fine; BuildRegional lets the finer ring win wherever it covers.
                    // Then the near window.
                    const auto rings=ringsOf(window);
                    const auto gather=[&] {
                        frame.clear();found=0;mosaics.clear();mosaics.resize(rings.size()+2);
                        for(size_t i=0;i<rings.size();++i)
                            add(rings[i],rings[i].span/2048.0,2048,i?96:64,mosaics[i],i==0,true);
                        // The near atlas is warped ~4x denser at its centre; ask for that, within the tile budget.
                        add(window,nearMetresPerPixel(window),4096,256,mosaics[rings.size()]);
                        add(centreOf(window),nearMetresPerPixel(window),4096,256,mosaics.back());
                    };
                    if(network) {
                        // The ground under the camera first, coarse before sharp, and sharpening as it streams
                        // in: (1) the window two zoom levels coarser (16 tiles), shown at once; (2) the near
                        // tiles, nearest the centre first, published every ~1.5 s while enough new ones arrive;
                        // (3) the wide rings, fetched in the background while the full near atlas is built.
                        // Each published atlas lays the latest near mosaic (holes where tiles are still on the
                        // way) over the coarse preview, over the rings on disk, over the globe.
                        double s,wst,n,e;bounds(window,s,wst,n,e);
                        EarthImageryTiles::Mosaic preview;
                        if(previewOn)_tiles->Build(s,wst,n,e,nearMetresPerPixel(window),1024,16,preview,imagery,true);
                        SourceView under;
                        const bool hasPreview=preview.tiles>preview.failures && !preview.pixels.empty();
                        if(hasPreview) {
                            under.image={preview.pixels.data(),preview.width,preview.height};
                            under.south=preview.south;under.west=preview.west;under.north=preview.north;under.east=preview.east;
                            under.featherMetres=std::clamp(.02*window.span,50.0,5000.0);
                        }
                        const auto publish=[&](const std::string& label) {
                            fetch=false;gather();fetch=true;
                            // Under the near mosaic, over the rings. On new ground with nothing on disk yet gather
                            // added no mosaic at all: then it is the only provider source (end()-1 of an empty
                            // frame crashed the worker).
                            auto at=frame.end();
                            for(auto it=frame.begin();it!=frame.end();++it)
                                if(it->image.pixels==mosaics[rings.size()].pixels.data() || it->image.pixels==mosaics.back().pixels.data()){at=it;break;}
                            if(hasPreview)frame.insert(at,under);
                            frame.insert(frame.end(),prepared.begin(),prepared.end());
                            auto staged=std::make_unique<Atlas>(BuildRegional(window,{nasa.data(),4096,2048},frame,AtlasSize,cancelled,FarAtlasSize));
                            if(staged->error.empty() && !staged->farPixels.empty() && !finalCovers(window)) {
                                finish(*staged,false);
                                std::snprintf(timing,sizeof(timing),"; %.2f s after the request, %u threads",since(requested),EarthParallel::Threads());
                                staged->sources=label+timing;
                                std::lock_guard lock(_mutex);if(!_stop && _version==version)_ready=std::move(staged);
                            }
                        };
                        if(preview.downloads>0 && !cancelled())
                            publish("(coarse preview) z"+std::to_string(preview.zoom)+" "+std::to_string(preview.downloads)+" new");
                        auto nearFetch=std::async(std::launch::async,[&]{
                            const unsigned near=_tiles->Prefetch(s,wst,n,e,nearMetresPerPixel(window),256,imagery);
                            double cs,cw,cn,ce;bounds(centreOf(window),cs,cw,cn,ce);
                            return near+_tiles->Prefetch(cs,cw,cn,ce,nearMetresPerPixel(window),256,imagery);});
                        uint64_t seen=_tiles->Arrivals();
                        int partials=0;
                        while(nearFetch.wait_for(std::chrono::milliseconds(1500))!=std::future_status::ready && !cancelled()) {
                            const uint64_t now=_tiles->Arrivals();
                            if(now-seen<24)continue; // not worth an atlas yet
                            seen=now;
                            publish("(near tiles streaming) "+std::to_string(++partials));
                        }
                        const unsigned nearDownloads=nearFetch.get();
                        auto ringFetch=std::async(std::launch::async,[&]{
                            for(size_t i=rings.size();i-- > 0 && !cancelled();) {
                                double rs,rw,rn,re;bounds(rings[i],rs,rw,rn,re);
                                _tiles->Prefetch(rs,rw,rn,re,rings[i].span/2048.0,i?96:64,imagery);
                            }});
                        if(nearDownloads>0 && !cancelled())
                            publish("(near tiles first) "+std::to_string(nearDownloads)+" new");
                        ringFetch.get();
                    }
                    const auto gatherStart=std::chrono::steady_clock::now();
                    gather();
                    gatherSeconds=since(gatherStart);
                    if(cancelled()){attempt->error="superseded";}
                }
                // Nothing cached yet and no prepared region: the first pass would only repeat the globe.
                if(!network && found==0 && prepared.empty())continue;
                frame.insert(frame.end(),prepared.begin(),prepared.end());
                if(attempt->error.empty())
                {
                    const auto buildStart=std::chrono::steady_clock::now();
                    *attempt=BuildRegional(window,{nasa.data(),4096,2048},frame,AtlasSize,cancelled,FarAtlasSize);
                    const double buildSeconds=since(buildStart);
                    std::string fed=network?"":"(cached first pass) ";
                    for(const auto& m:mosaics)
                        fed+="z"+std::to_string(m.zoom)+" "+std::to_string(m.tiles-m.failures)+"/"+std::to_string(m.tiles)+
                             " tiles ("+std::to_string(m.downloads)+" new), ";
                    // Where the time went: mosaics (tile fetch + compose), the atlas build, and the whole pass.
                    std::snprintf(timing,sizeof(timing),"; mosaics %.2f s, atlases %.2f s, pass %.2f s, %.2f s after the request, %u threads",
                        gatherSeconds,buildSeconds,since(passStart),since(requested),EarthParallel::Threads());
                    attempt->sources=fed+std::to_string(prepared.size())+" prepared"+timing;
                }
                if(!network) {
                    // Every tile of every mosaic was already on disk: the network pass would fetch nothing
                    // and rebuild this very atlas (as long again as the first pass). Done.
                    const bool complete=found>0 && std::all_of(mosaics.begin(),mosaics.end(),
                        [](const EarthImageryTiles::Mosaic& m){return m.failures==0;});
                    if(attempt->error.empty() && (complete || !finalCovers(window))) {
                        finish(*attempt,complete);
                        if(complete)attempt->sources+=" (complete)";
                        std::lock_guard lock(_mutex);
                        if(!_stop && _version==version)_ready=std::move(attempt);
                        if(complete){finished=true;markFinal(window);break;}
                    }
                    continue;
                }
                finish(*attempt,true);
                result=std::move(attempt);
            }
        } catch(const std::exception& e) {sourceError=e.what();result->error=sourceError;finished=false;}
        if(!finished){
            if(result->error.empty() && result->cellPresent && result->final)markFinal(window);
            std::lock_guard lock(_mutex);if(!_stop && _version==version)_ready=std::move(result);
        }
        // The build pre-empted any prefetch; carry on with what is still ahead (done windows are skipped).
        {std::lock_guard lock(_mutex);if(!_prefetch.empty())_prefetchPending=true;}
    }
}
}
