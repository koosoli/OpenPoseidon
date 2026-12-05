#pragma once

#include <Poseidon/World/Entities/Infantry/Head.hpp>


namespace Poseidon
{
class ClothKnot
{
	public:
	Vector3 _pos,_prev,_vel,_norm;
    // Pole (model) space, as of the last step: what the flag draws (stays on a moving pole).
    Vector3 _mPos, _mNorm;
};

template <class Type>
class Array2DCloth
{
	Temp<Type> _data;
	int _w,_h;

	public:
	void Dim( int w, int h )
	{
		_w=w, _h=h;
		_data.Realloc(w*h);
	}
	void Clear() {_w=0, _h=0, _data.Free();}
	int W() const {return _w;}
	int H() const {return _h;}
	const Type &Get( int x, int y ) const {return _data[y*_w+x];}
	Type &Set( int x, int y ) {return _data[y*_w+x];}

	const Type &operator ()( int x, int y ) const {return _data[y*_w+x];}
	Type &operator ()( int x, int y ) {return _data[y*_w+x];}

	const Type &operator []( int offset ) const {return _data[offset];}
	Type &operator []( int offset ) {return _data[offset];}

	int CoordOffset( int x, int y ) const {return x+y*_w;}
	int XFromOffset( int id ) const {return id%_w;}
	int YFromOffset( int id ) const {return id/_w;}
};

// Flag cloth: a small rectangular grid of knots in the flag model's X/Y plane, the column at
// xMin pinned to the pole. Position-based dynamics (predict, then distance / shear / bending
// constraints and pole tethers solved Gauss-Seidel from the pole outwards), driven by gravity
// and a per-triangle drag + lift wind force with a travelling ripple, so a flag streams and
// flutters in steady wind. Replaces the 2001 explicit spring integrator, which needed ~4
// substeps of 81 knots x 8 springs per frame and, on wgpu, never reached the screen anyway.
class ClothObject
{
private:

	Array2DCloth<ClothKnot> _knots;
	float _xMin,_yMin,_zRest;
	float _xSize, _ySize;
	float _knotMass;

	Matrix4 _pinFrame;      // pole frame of the last call (to carry the cloth over a pause)
	bool _paused = true;    // not stepped since the last Pause (or ever)
	bool _simulated = false;// has stepped at least once: the pose differs from the authored mesh
	float _clock = 0;       // ripple phase clock
	float _phase = 0;       // per-flag ripple offset, so neighbouring flags do not wave in step
	float _acc = 0;         // time not yet stepped
	uint32_t _revision = 0; // changes whenever the model-space pose does (unique across flags)
	uint32_t _drawnRevision[4] = {0, 0, 0, 0};

	void Step(Matrix4Val pos, Vector3Val velocity, float h, Vector3Val wind);
	void UpdateNormals();
	void UpdateModelSpace(Matrix4Val pos);

public:
	ClothObject();
	~ClothObject();

	//! cols x rows knots spanning [xMin, xMin+sizeX] x [yMin, yMin+sizeY] at model z = zRest.
	void Init
	(
		int cols, int rows,
		Matrix4Val pos,
		float xMin, float yMin, float zRest,
		float sizeX, float sizeY,
		float phase
	);
	void InitPos( Matrix4Val pos, Vector3Val vel );

	// get results (world space, as of the last step)
	Vector3Val GetPosition( float x, float y ) const;
	Vector3Val GetNormal( float x, float y ) const;
	// for drawing: pole (model) space, as of the last step
	Vector3Val GetModelPosition( float x, float y ) const;
	Vector3Val GetModelNormal( float x, float y ) const;
	//! Changes whenever the model-space pose does; never 0, unique across all cloths.
	uint32_t Revision() const {return _revision;}
	//! Revision last handed to the renderer for a LOD (0: none, or forgotten). While it equals
	//! Revision(), the renderer's copy of this flag is current and the shape need not be posed.
	uint32_t DrawnRevision(int level) const {return level >= 0 && level < 4 ? _drawnRevision[level] : 0;}
	void SetDrawnRevision(int level, uint32_t revision) {if (level >= 0 && level < 4) _drawnRevision[level] = revision;}
	void ForgetDrawn() {for (uint32_t& r : _drawnRevision) r = 0;}

	float GetSizeX() const {return _xSize;}
	float GetSizeY() const {return _ySize;}
	float GetMinX() const {return _xMin;}
	float GetMinY() const {return _yMin;}
	int Knots() const {return _knots.W()*_knots.H();}

	//! True once the cloth has stepped: its pose then replaces the authored mesh.
	bool Simulated() const {return _simulated;}
	//! Stop stepping (out of range / not drawn). The pose is kept; the next Simulate carries it
	//! rigidly to wherever the pole has moved meanwhile.
	void Pause() {_paused = true;}

	//! Advance by `time` with the pole at `pos`, in fixed steps; returns the steps taken. The
	//! pole's velocity is derived from how far `pos` moved since the last call.
	int Simulate
	(
		Matrix4Val pos,
		float time, Vector3Par wind
	);
};
}  // namespace Poseidon
