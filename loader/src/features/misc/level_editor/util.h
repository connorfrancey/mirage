#pragma once

#include "game/game.h"
#include "render/math.h"

#include <cmath>
#include <utility>

namespace level_editor
{
    template <class F>
    inline void Run(F&& f)
    {
        game::RunOnGameThread(std::forward<F>(f));
    }

    namespace math
	{
		using rmath::Vec3;
		const float kPi = rmath::kPi;
		const float kRotUnits = 65536.f / (2.f * rmath::kPi); // Rotator units per radian
		const float kDegToUnits = 65536.f / 360.f;

		inline float Comp(const Vec3& v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }
		inline Vec3 Cross(const Vec3& a, const Vec3& b) { return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
		inline float Snap(float v, float step) { return step > 0.f ? std::round(v / step) * step : v; }

		// An orthonormal frame: X (forward), Y (right), Z (up) in Unreal's convention
		struct Axes
		{
			Vec3 v[3] = {Vec3{1.f, 0.f, 0.f}, Vec3{0.f, 1.f, 0.f}, Vec3{0.f, 0.f, 1.f}};
		};
		inline Axes WorldAxes() { return Axes{}; }
		inline Axes AxesOf(const int rot[3]) // rot: pitch, yaw, roll
		{
			const rmath::Mat4 m = rmath::RotationMatrix(rot[0], rot[1], rot[2]);
			Axes a;
			for (int r = 0; r < 3; ++r) a.v[r] = Vec3{m.m[r][0], m.m[r][1], m.m[r][2]};
			return a;
		}

		// The camera's axes and the projection scale for a w x h view
		struct View
		{
			Vec3 at, forward, right, up;
			float scale, w, h;
		};
		inline View ViewOf(const rmath::Camera& c, float w, float h)
		{
			const rmath::Mat4 m = rmath::RotationMatrix(c.pitch, c.yaw, c.roll);
			const float fov = (c.fov > 1.f ? c.fov : 90.f) * rmath::kPi / 180.f;
			return {c.pos, Vec3{m.m[0][0], m.m[0][1], m.m[0][2]}, Vec3{m.m[1][0], m.m[1][1], m.m[1][2]}, Vec3{m.m[2][0], m.m[2][1], m.m[2][2]},
					(w * 0.5f) / std::tan(fov * 0.5f), w, h};
		}

		inline bool ToScreen(const View& v, const Vec3& p, float& x, float& y, float* depth = nullptr)
		{
			const Vec3 d = p - v.at;
			const float z = rmath::Dot(d, v.forward);
			if (z < 1.f) return false;
			x = v.w * 0.5f + rmath::Dot(d, v.right) / z * v.scale;
			y = v.h * 0.5f - rmath::Dot(d, v.up) / z * v.scale;
			if (depth) *depth = z;
			return true;
		}

		// The world direction under a screen point
		inline Vec3 RayDir(const View& v, float x, float y)
		{
			return rmath::Normalize(v.forward + v.right * ((x - v.w * 0.5f) / v.scale) + v.up * ((v.h * 0.5f - y) / v.scale));
		}

		// Where a ray (origin o, unit direction d) meets the plane through p with normal n
		inline bool RayPlane(const Vec3& o, const Vec3& d, const Vec3& p, const Vec3& n, Vec3& hit)
		{
			const float denom = rmath::Dot(d, n);
			if (std::fabs(denom) < 1e-4f) return false;
			const float t = rmath::Dot(p - o, n) / denom;
			if (t < 0.f) return false;
			hit = o + d * t;
			return true;
		}

		// The parameter along the line (origin a0, unit direction ad) closest to a ray (origin o, unit direction d)
		inline bool RayAxis(const Vec3& o, const Vec3& d, const Vec3& a0, const Vec3& ad, float& t)
		{
			const Vec3 w0 = o - a0;
			const float b = rmath::Dot(d, ad), dd = rmath::Dot(d, w0), e = rmath::Dot(ad, w0);
			const float denom = 1.f - b * b;
			if (std::fabs(denom) < 1e-4f) return false;
			t = (e - b * dd) / denom;
			return true;
		}
	}
}