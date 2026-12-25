#include "Common/Math/lin/matrix4x4.h"

#include <cstdio>

#include "Common/Math/lin/vec3.h"
#include "Common/Math/fast/fast_matrix.h"

#ifdef _WIN32
#undef far
#undef near
#endif

// See http://code.google.com/p/oolongengine/source/browse/trunk/Oolong+Engine2/Math/neonmath/neon_matrix_impl.cpp?spec=svn143&r=143	when we need speed
// no wait. http://code.google.com/p/math-neon/

namespace Lin {

Vec3 Vec3::operator *(const Matrix4x4 &m) const {
	return Vec3(x*m.xx + y*m.yx + z*m.zx + m.wx,
		x*m.xy + y*m.yy + z*m.zy + m.wy,
		x*m.xz + y*m.yz + z*m.zz + m.wz);
}

Matrix4x4 Matrix4x4::transpose() const
{
	Matrix4x4 out;
	out.xx = xx;out.xy = yx;out.xz = zx;out.xw = wx;
	out.yx = xy;out.yy = yy;out.yz = zy;out.yw = wy;
	out.zx = xz;out.zy = yz;out.zz = zz;out.zw = wz;
	out.wx = xw;out.wy = yw;out.wz = zw;out.ww = ww;
	return out;
}

Matrix4x4 Matrix4x4::operator * (const Matrix4x4 &other) const 
{
	Matrix4x4 temp;
	fast_matrix_mul_4x4(temp.m, other.m, this->m);
	return temp;
}


}
