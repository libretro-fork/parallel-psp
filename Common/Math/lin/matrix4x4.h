#ifndef _MATH_LIN_MATRIX4X4_H
#define _MATH_LIN_MATRIX4X4_H

#include "Common/Math/lin/vec3.h"

namespace Lin {

class Quaternion;

class Matrix4x4 {
public:
	union {
		struct {
			float xx, xy, xz, xw;
			float yx, yy, yz, yw;
			float zx, zy, zz, zw;
			float wx, wy, wz, ww;
		};
		float m[16];
	};

	const Vec3 right() const {return Vec3(xx, xy, xz);}
	const Vec3 up()		const {return Vec3(yx, yy, yz);}
	const Vec3 front() const {return Vec3(zx, zy, zz);}
	const Vec3 move()	const {return Vec3(wx, wy, wz);}

	const float &operator[](int i) const {
		return *(((const float *)this) + i);
	}
	float &operator[](int i) {
		return *(((float *)this) + i);
	}
	Matrix4x4 operator * (const Matrix4x4 &other) const ;
	void operator *= (const Matrix4x4 &other) {
		*this = *this * other;
	}
	void empty() {
		memset(this, 0, 16 * sizeof(float));
	}
	static Matrix4x4 identity() {
		Matrix4x4 id;
		id.setIdentity();
		return id;
	}
	void setIdentity() {
		empty();
		xx = yy = zz = ww = 1.0f;
	}

	Matrix4x4 transpose() const;

	// Exact angles to avoid any artifacts.
	void setRotationZ90() {
		empty();
		float c = 0.0f;
		float s = 1.0f;
		xx = c; xy = s;
		yx = -s; yy = c;
		zz = 1.0f;
		ww = 1.0f;
	}
	void setRotationZ180() {
		empty();
		float c = -1.0f;
		float s = 0.0f;
		xx = c; xy = s;
		yx = -s; yy = c;
		zz = 1.0f;
		ww = 1.0f;
	}
	void setRotationZ270() {
		empty();
		float c = 0.0f;
		float s = -1.0f;
		xx = c; xy = s;
		yx = -s; yy = c;
		zz = 1.0f;
		ww = 1.0f;
	}



};

}  // namespace Lin

#endif	// _MATH_LIN_MATRIX4X4_H

