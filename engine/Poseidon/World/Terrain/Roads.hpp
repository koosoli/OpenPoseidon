#pragma once

#include <Poseidon/Core/Types.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Material.hpp>
#include <Poseidon/Foundation/Containers/SmallArray.hpp>
#include <Poseidon/Foundation/Containers/BigArray.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>

#include <Poseidon/Foundation/Containers/Array2D.hpp>
#include <map>
#include <memory>
#include <unordered_map>
#include <string>
#include <vector>

namespace Poseidon
{
// Lift the ribbon above the underlying terrain to avoid z-fighting.
// Ground collision and road surface queries use the same height.
constexpr float RoadWaySurfaceOffset = 0.075f;

class RoadLink
{
	enum {NCon=8};
	Vector3 _pos[NCon];
	RoadLink *_con[NCon];
	int _nCon;

	int _locks;
	OLink<Object> _object;
	float _wayHalfWidth = 0; // positive for generated way segments
	Texture *_wayTexture = nullptr;
	bool IsWayInside(Vector3Val pos, float size) const; // implemented by generated-way module

	public:
	RoadLink( Object *object, Vector3 *pos, int c );
	RoadLink( Vector3Par from, Vector3Par to, float width, Texture *texture ); // no P3D object
	~RoadLink(){}

	__forceinline int NConnections() const {return _nCon;}
	__forceinline int MaxConnections() const {return NCon;}
	__forceinline const Vector3 *PosConnections() const {return _pos;}
	__forceinline RoadLink * const *Connections() const {return _con;}
	__forceinline void SetConnection( int i, RoadLink *con ){_con[i]=con;}

	void AddConnection( Vector3Par pos, RoadLink *con );
	void UpdateWayHeights(Landscape *land);
	Vector3 GetCenter() const;
	float NearestConnectionDist2(Vector3Val pos) const;

	bool IsLocked() const {return _locks > 0 || (_wayHalfWidth <= 0 && (!_object || _object->IsDammageDestroyed()));}
	void Lock() {_locks++;}
	void Unlock() {_locks--;}

	Object *GetObject() const {return _object;}
	bool IsWay() const {return _wayHalfWidth > 0;}
	Texture *WayTexture() const {return _wayTexture;}
	bool IsInside(Vector3Val pos, float size) const;
	
	USE_FAST_ALLOCATOR
};

class RoadListFull: public SmallArray< SRef<RoadLink> >
{
	public:
	USE_FAST_ALLOCATOR
};

// assume many RoadLists will be empty
class RoadList
{
	SRef<RoadListFull> _list;

	public:
	int Size() const {return ( _list ? _list->Size() : 0 );}
	RoadLink *operator [] ( int i ) const {PoseidonAssert(_list);return (*_list)[i];}
	int Add( RoadLink *object )
	{
		if( !_list ) _list=new RoadListFull;
		return _list->Add(object);
	}
	void Replace( int index, RoadLink *link ){_list->Set(index)=link;}
	void Delete( int index )
	{
		PoseidonAssert( _list );
		_list->Delete(index);
		if( _list->Size()==0 ) _list.Free();
	}
	void Compact()
	{
		if( _list )
		{
			_list->Compact();
			if( _list->Size()==0 ) _list.Free();
		}
	}
	void Clear() {_list.Free();}
};

#define BIG_ARRAY BigArrayNormal
//#define BIG_ARRAY BigArray

typedef StaticArray<Vector3> RoadPathArray;

// OSM-style polyline edges. Their texture is the same Texture used by road
// roadway polygons, so surface sounds and ground effects use the same material.
struct RoadWaySegment
{
    Vector3 from, to;
    float width = 0;
    Ref<Texture> texture; // visible road surface
    Ref<Texture> surfaceTexture; // donor roadway/contact texture
};



// One `way` record of a <world>.ways sidecar (docs/road-ways.md).
struct RoadWayDefinition
{
    float width = 0;
    std::string texture; // donor=<p3d>, a .p3d path, or a texture path
    std::vector<long long> nodes;
    std::string material; // A3-ROADS: the RoadsLib RVMAT (normal map); empty for a .ways record
};
// Parse a sidecar. False rejects the whole file (unknown record, duplicate node, bad width...).
bool ReadRoadWayDefinitions(const std::string &data, std::unordered_map<long long, Vector3> &nodes,
                            std::vector<RoadWayDefinition> &ways);

// A3-ROADS (RoadWaysArma.cpp): an Arma 3 / Arma 2 Terrain Builder road shapefile as ways.
struct ArmaRoadType
{
    float width = 0;
    std::string texture;  // RoadsLib mainStrTex
    std::string material; // RoadsLib mainMat
};
struct ArmaRoadShapeStats
{
    int records = 0, ways = 0, nodes = 0, skipped = 0, pointsOutside = 0;
    float originX = 0, originZ = 0; // the false origin taken off (Terrain Builder: 200 000 m easting)
};
// RoadsLib.cfg: road type number (class RoadNNNN) -> width / texture / material.
std::map<int, ArmaRoadType> ReadArmaRoadsLib(const std::string &text);
// roads.shp + roads.dbf (ID column = RoadsLib type) + RoadsLib.cfg -> nodes and ways in world metres.
// Coincident points share a node; long polylines are split. False when nothing usable was read.
bool ReadArmaRoadShapefile(const std::string &shp, const std::string &dbf, const std::string &roadsLib,
                           float worldSize, std::unordered_map<long long, Vector3> &nodes,
                           std::vector<RoadWayDefinition> &ways, ArmaRoadShapeStats &stats);

// Map rendering uses unsampled source segments to avoid tens of thousands
// of 2-metre draw calls when zoomed out.
struct RoadWayMapSegment
{
    Vector3 from, to;
    float width;
};

// PERF-ROAD-BATCH (ALTIS-PERF, WGR_ROAD_BATCH=0 off): a run of CONSECUTIVE way meshes (in draw order) that draw
// identically -- one section each, the same texture, material, shape flags and blend class -- also kept as ONE
// mesh, their vertices and faces in the same order. A frame in which every member passes the cull, with the same
// light selection, draws the merged mesh instead of `count` meshes; anything else draws the members as before.
struct RoadWayBatch
{
    uint32_t first = 0;
    uint32_t count = 0;
    std::unique_ptr<Shape> merged; // null when count == 1
};

class RoadNet: public RefCount
{
	// road information kept separate from objects (in object-like manner)

	//BIG_ARRAY<RoadList,LandRange,LandRange> _roads; // all roads
	Array2D<RoadList> _roads;
	std::vector<RoadWaySegment> _waySegments;
	std::vector<RoadWayMapSegment> _wayMapSegments;
	const Landscape *_builtForLandscape = nullptr;
	std::string _builtForName;
	std::vector<std::unique_ptr<Shape>> _wayMeshes;
	std::vector<Ref<TexMaterial>> _wayMaterials; // hold donor visual materials across preview transitions
	std::vector<RoadWayBatch> _wayBatches; // PERF-ROAD-BATCH
	void BuildWayBatches();
	//BIG_ARRAY<RoadList,LandRange,LandRange> _roads; // all roads

	RoadList &SelectRoadList( float x, float z );
	void LoadWays(Landscape *land);
	void ConnectWayJunctions();

	public:
	RoadNet();
	~RoadNet() override;

	void Scan( Landscape *land ); // scan landscape
	void Connect(); // connect as necessary
	void Optimize(); // merge small straight elements
	void Compact(); // optimize memory picture

	void Build( Landscape *land ); // all steps together
	bool IsBuiltFor(const Landscape *land) const;
	void RefreshWayHeights(Landscape *land); // update meshes in place, preserve AI road links

	bool HasWays() const {return !_waySegments.empty();}
	// Spatial queries and procedural rendering share the exact way data.
	bool WaySurface(float x, float z, float tolerance, Texture **texture = nullptr) const;
	const std::vector<std::unique_ptr<Shape>> &WayMeshes() const {return _wayMeshes;}
	const std::vector<RoadWayBatch> &WayBatches() const {return _wayBatches;}
	const std::vector<RoadWaySegment> &WaySegments() const {return _waySegments;}
	const std::vector<RoadWayMapSegment> &WayMapSegments() const {return _wayMapSegments;}

	bool SearchPath( Vector3Par from, Vector3Par to, RoadPathArray &path, float prec = 0) const;
	// Reduce fine road links to steering goals without losing road bends.
	static void SampleWayRoute(const RoadPathArray &route, std::vector<Vector3> &goals, float spacing = 18.f);
	// Preserve donor P3D texture sampling and alpha flags on generated road faces.
	static int WayFaceFlags(int donorFlags, bool donorProvided, bool blendTexture);
	// wgpu: route generated faces / the ribbon draw like stock roads (IsOnSurface, not OnSurface).
	// gpuConform=false (GL33) returns the original port's flags unchanged.
	static int WaySurfaceRouting(int faceFlags, bool gpuConform);
	static int WayDrawSpec(int shapeSpecial, bool gpuConform);
	// Per-vertex normal and clip hints of a ribbon vertex. gpuConform: ClipLandOn and the flat
	// GPU-convention road normal (0,-1,0); otherwise the original WayLitNormal / donor clip.
	static void WayVertexStyle(bool gpuConform, Vector3Par terrainNormal, bool donorNormalDown, bool hasDonorClip,
	                           ClipFlags donorClip, Vector3 &normal, ClipFlags &clip);
	// Preserve the donor model's vertex-lighting hemisphere on terrain slopes.
	static Vector3 WayLitNormal(Vector3Par terrainNormal, bool donorNormalDown);
	static void AddWayQuad(Shape &mesh, Poly &face, int previousRow, int nextRow);
	const RoadLink *IsOnRoad( Vector3Par pos, float size ) const;
	Vector3 GetNearestRoadPoint( Vector3Par pos ) const;
	bool GetNearestWayPoint(Vector3Par pos, float maxDistance, Vector3 &nearest) const;
	inline RoadList &GetRoadList( int xx, int zz ); // used for diags

	bool IsLocked( Vector3Par pos, float size ) const;
};

inline RoadList &RoadNet::GetRoadList( int xx, int zz )
{
	if( !InRange(xx,zz) )
	{
		// find nearest in-range square and use it
		if( xx<0 ) xx=0;else if( xx>LandRange-1 ) xx=LandRange-1;
		if( zz<0 ) zz=0;else if( zz>LandRange-1 ) zz=LandRange-1;
		PoseidonAssert( InRange(xx,zz) );
	}
	return _roads(xx,zz);
}

extern SRef<RoadNet> GRoadNet;

}  // namespace Poseidon
