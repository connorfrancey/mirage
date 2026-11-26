#include "features/misc/level_editor/gizmo.h"
#include "features/misc/level_editor/scene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace level_editor
{
	namespace
	{
		using math::Vec3;

		constexpr float kPick = 8.f; // Pixels from a handle that still hit it
		constexpr int kRingSteps = 64;

		const ImU32 kAxisColor[3] = {IM_COL32(230, 70, 60, 255), IM_COL32(80, 210, 90, 255), IM_COL32(70, 130, 240, 255)};
		const ImU32 kHot = IM_COL32(255, 225, 70, 255);

		// The rotator component each axis turns (X: roll, Y: pitch, Z: yaw), and the sign that makes a drag follow the ring.
		// Yaw and pitch follow the camera maths in Add (yaw turns X toward Y, pitch X toward Z); if a ring turns the wrong
		// way on your build (roll is the one not checked against the engine), flip its sign here.
		constexpr int kRotIndex[3] = {2, 0, 1};
		constexpr float kRotSign[3] = {1.f, -1.f, 1.f};

		int AxisOf(Handle h) { return h >= Handle::X && h <= Handle::Z ? static_cast<int>(h) - 1 : -1; }
		int PlaneOf(Handle h) { return h >= Handle::PlaneYZ && h <= Handle::PlaneXY ? static_cast<int>(h) - 4 : -1; }
		Handle AxisHandle(int k) { return static_cast<Handle>(1 + k); }
		Handle PlaneHandle(int n) { return static_cast<Handle>(4 + n); }

		ImU32 WithAlpha(ImU32 c, int a) { return (c & 0x00FFFFFFu) | (static_cast<ImU32>(a) << 24); }

		float DistanceToSegment(ImVec2 p, ImVec2 a, ImVec2 b)
		{
			const float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
			const float t = len2 > 0.f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.f, 1.f) : 0.f;
			return std::hypot(a.x + dx * t - p.x, a.y + dy * t - p.y);
		}

		bool InQuad(ImVec2 p, const ImVec2 q[4])
		{
			bool pos = false, neg = false;
			for (int i = 0; i < 4; ++i) {
				const ImVec2 a = q[i], b = q[(i + 1) % 4];
				const float c = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
				pos |= c > 0.f;
				neg |= c < 0.f;
			}
			return !(pos && neg);
		}

		// One frame's projected handles
		struct Frame
		{
			math::View v{};
			Vec3 pivot{0.f, 0.f, 0.f}, ax[3]{};
			float len = 0.f; // An axis's length in world units
			ImVec2 o{}, tip[3]{};
			bool tipOk[3]{};
			ImVec2 ring[3][kRingSteps + 1]{};
			bool ringOk[3][kRingSteps + 1]{}, ringFront[3][kRingSteps + 1]{};
		};

		bool Screen(const Frame& f, const Vec3& p, ImVec2& out) { return math::ToScreen(f.v, p, out.x, out.y); }

		void BuildTips(Frame& f)
		{
			for (int k = 0; k < 3; ++k) f.tipOk[k] = Screen(f, f.pivot + f.ax[k] * f.len, f.tip[k]);
		}

		void BuildRings(Frame& f)
		{
			const float r = f.len * 0.85f;
			for (int k = 0; k < 3; ++k) {
				const Vec3 u = f.ax[(k + 1) % 3], w = f.ax[(k + 2) % 3];
				for (int i = 0; i <= kRingSteps; ++i) {
					const float a = 2.f * math::kPi * static_cast<float>(i) / kRingSteps;
					const Vec3 d = u * (std::cos(a) * r) + w * (std::sin(a) * r);
					f.ringOk[k][i] = Screen(f, f.pivot + d, f.ring[k][i]);
					f.ringFront[k][i] = rmath::Dot(d, f.v.at - f.pivot) > 0.f; // The half facing the camera is the one you can grab
				}
			}
		}

		bool PlaneQuad(const Frame& f, int n, ImVec2 q[4])
		{
			const Vec3 a = f.ax[(n + 1) % 3], b = f.ax[(n + 2) % 3];
			const float lo = 0.28f * f.len, hi = 0.55f * f.len;
			const Vec3 c[4] = {f.pivot + a * lo + b * lo, f.pivot + a * hi + b * lo, f.pivot + a * hi + b * hi, f.pivot + a * lo + b * hi};
			for (int i = 0; i < 4; ++i)
				if (!Screen(f, c[i], q[i])) return false;
			return true;
		}

		Handle Hit(const Frame& f, Tool tool, ImVec2 m)
		{
			if (tool == Tool::Rotate) {
				float best = kPick;
				int hit = -1;
				for (int k = 0; k < 3; ++k)
					for (int i = 0; i < kRingSteps; ++i) {
						if (!f.ringOk[k][i] || !f.ringOk[k][i + 1] || !f.ringFront[k][i] || !f.ringFront[k][i + 1]) continue;
						const float d = DistanceToSegment(m, f.ring[k][i], f.ring[k][i + 1]);
						if (d < best) best = d, hit = k;
					}
				return hit < 0 ? Handle::None : AxisHandle(hit);
			}
			if (std::hypot(m.x - f.o.x, m.y - f.o.y) < 10.f) return Handle::Center;
			if (tool == Tool::Translate)
				for (int n = 0; n < 3; ++n) {
					ImVec2 q[4];
					if (PlaneQuad(f, n, q) && InQuad(m, q)) return PlaneHandle(n);
				}
			float best = kPick;
			int hit = -1;
			for (int k = 0; k < 3; ++k) {
				if (!f.tipOk[k]) continue;
				const float d = DistanceToSegment(m, f.o, f.tip[k]);
				if (d < best) best = d, hit = k;
			}
			return hit < 0 ? Handle::None : AxisHandle(hit);
		}

		// The angle of the mouse's ray around ring k, measured in the ring's own plane
		bool RingAngle(const Frame& f, ImVec2 m, int k, float& angle)
		{
			Vec3 hit{0.f, 0.f, 0.f};
			if (!math::RayPlane(f.v.at, math::RayDir(f.v, m.x, m.y), f.pivot, f.ax[k], hit)) return false;
			const Vec3 d = hit - f.pivot;
			angle = std::atan2(rmath::Dot(d, f.ax[(k + 2) % 3]), rmath::Dot(d, f.ax[(k + 1) % 3]));
			return true;
		}

		Edit StartEdit(int index, const float loc[3], const int rot[3], float scale)
		{
			Edit e;
			e.index = index;
			for (int k = 0; k < 3; ++k) e.location[k] = loc[k], e.rotation[k] = rot[k];
			e.scale = scale;
			return e;
		}
	}

	bool Gizmo::Update(const Snapshot& s, const Settings& st, const rmath::Camera& cam, float w, float h)
	{
		ImGuiIO& io = ImGui::GetIO();

		// What the gizmo moves: the selected entries that aren't locked
		std::vector<int> ids;
		for (int i : s.selection)
			if (i >= 0 && i < static_cast<int>(s.actors.size()) && !s.locked[i]) ids.push_back(i);
		if (!cam.valid || ids.empty() || st.tool == Tool::Select) {
			Reset();
			return false;
		}

		Frame f;
		f.v = math::ViewOf(cam, w, h);

		if (!drag_) {
			Vec3 sum{0.f, 0.f, 0.f};
			for (int i : ids) {
				const float* l = s.actors[i].location;
				sum = sum + Vec3{l[0], l[1], l[2]};
			}
			pivot0_ = sum * (1.f / static_cast<float>(ids.size()));
			shift_ = Vec3{0.f, 0.f, 0.f};
			worldAxes_ = !(ids.size() == 1 && st.space == Space::Local);
			ax_ = worldAxes_ ? math::WorldAxes() : math::AxesOf(s.actors[ids[0]].rotation);
		}

		// Projects the handles for the pivot as it is now (called again after a drag moves it)
		auto build = [&]() {
			f.pivot = pivot0_ + shift_;
			for (int k = 0; k < 3; ++k) f.ax[k] = ax_.v[k];
			float depth = 0.f;
			if (!math::ToScreen(f.v, f.pivot, f.o.x, f.o.y, &depth)) return false;
			f.len = st.gizmoSize * depth / f.v.scale;
			if (st.tool == Tool::Rotate)
				BuildRings(f);
			else
				BuildTips(f);
			return true;
		};
		if (!build()) {
			Reset();
			return false;
		}

		const ImVec2 m = io.MousePos;

		if (!drag_) {
			hover_ = io.WantCaptureMouse ? Handle::None : Hit(f, st.tool, m);
			if (hover_ != Handle::None && ImGui::IsMouseClicked(0)) {
				handle_ = hover_;
				tool_ = st.tool;
				drag_ = true;
				pushed_ = false;
				len0_ = f.len;
				mouse0_ = m;
				angLast_ = angTotal_ = 0.f;
				readout_[0] = 0;
				start_.clear();
				std::vector<int> moved = ids;
				if (tool_ == Tool::Translate)		// A parent carries its children (rotate and scale act on the selection only)
					for (int i : ids)
						for (int d : scene::Descendants(s.actors, s.actors[i].id))
							if (!s.locked[d] && std::find(moved.begin(), moved.end(), d) == moved.end()) moved.push_back(d);
				for (int i : moved) {
					const EditActor& a = s.actors[i];
					start_.push_back({i, {a.location[0], a.location[1], a.location[2]}, {a.rotation[0], a.rotation[1], a.rotation[2]}, a.scale});
				}
				const Vec3 ray = math::RayDir(f.v, m.x, m.y);
				const int k = AxisOf(handle_), n = PlaneOf(handle_);
				bool ok = true;
				if (tool_ == Tool::Rotate)
					ok = RingAngle(f, m, k, angLast_);
				else if (k >= 0)
					ok = math::RayAxis(f.v.at, ray, pivot0_, f.ax[k], t0_);
				else if (tool_ == Tool::Translate)
					ok = math::RayPlane(f.v.at, ray, pivot0_, n >= 0 ? f.ax[n] : f.v.forward, hit0_);
				if (!ok) Reset();
			}
		} else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(1)) {
			if (pushed_) Run([] { CancelEdit(); });
			Reset();
		} else if (!ImGui::IsMouseDown(0)) {
			Reset();
		} else if (io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f) {
			std::vector<Edit> out;
			out.reserve(start_.size());
			const Vec3 ray = math::RayDir(f.v, m.x, m.y);
			const int k = AxisOf(handle_), n = PlaneOf(handle_);

			if (tool_ == Tool::Translate) {
				Vec3 delta{0.f, 0.f, 0.f};
				bool active[3] = {false, false, false}, ok = false;
				const bool center = k < 0 && n < 0;
				if (k >= 0) {
					float t = 0.f;
					if ((ok = math::RayAxis(f.v.at, ray, pivot0_, f.ax[k], t))) delta = f.ax[k] * (t - t0_), active[k] = true;
				} else {
					Vec3 hit{0.f, 0.f, 0.f};
					const Vec3 normal = n >= 0 ? f.ax[n] : f.v.forward; // The centre slides on the camera's plane
					if ((ok = math::RayPlane(f.v.at, ray, pivot0_, normal, hit))) {
						delta = hit - hit0_;
						if (n >= 0)
							active[(n + 1) % 3] = active[(n + 2) % 3] = true;
						else
							active[0] = active[1] = active[2] = true;
					}
				}
				if (ok) {
					if (const float grid = st.Grid(); grid > 0.f) {
						// In the world the pivot lands on the grid; along local axes the move itself is a multiple of it
						const math::Axes sax = center ? math::WorldAxes() : ax_;
						const bool absolute = center || worldAxes_;
						Vec3 snapped{0.f, 0.f, 0.f};
						for (int a = 0; a < 3; ++a) {
							if (!active[a]) continue;
							float c = rmath::Dot(delta, sax.v[a]);
							if (absolute) {
								const float base = rmath::Dot(pivot0_, sax.v[a]);
								c = math::Snap(base + c, grid) - base;
							} else
								c = math::Snap(c, grid);
							snapped = snapped + sax.v[a] * c;
						}
						delta = snapped;
					}
					shift_ = delta;
					for (const Start& t : start_) {
						Edit e = StartEdit(t.index, t.location, t.rotation, t.scale);
						e.location[0] += delta.x, e.location[1] += delta.y, e.location[2] += delta.z;
						out.push_back(e);
					}
					std::snprintf(readout_, sizeof readout_, "%+.0f  %+.0f  %+.0f", delta.x, delta.y, delta.z);
				}
			} else if (tool_ == Tool::Rotate) {
				float angle = 0.f;
				if (RingAngle(f, m, k, angle)) {
					float d = angle - angLast_;
					if (d > math::kPi) d -= 2.f * math::kPi;
					if (d < -math::kPi) d += 2.f * math::kPi;
					angLast_ = angle;
					angTotal_ += d;
					float total = angTotal_;
					if (const float step = st.Angle() * math::kPi / 180.f; step > 0.f) total = math::Snap(total, step);
					const int units = static_cast<int>(std::lround(total * kRotSign[k] * math::kRotUnits));
					for (const Start& t : start_) {
						Edit e = StartEdit(t.index, t.location, t.rotation, t.scale);
						e.rotation[kRotIndex[k]] += units;
						out.push_back(e);
					}
					std::snprintf(readout_, sizeof readout_, "%+.1f deg", total * 180.f / math::kPi);
				}
			} else {
				float factor = 1.f;
				if (k >= 0) {
					float t = 0.f;
					factor = math::RayAxis(f.v.at, ray, pivot0_, f.ax[k], t) ? 1.f + (t - t0_) / len0_ : 1.f;
				} else
					factor = 1.f + ((m.x - mouse0_.x) - (m.y - mouse0_.y)) / 200.f;
				factor = std::max(factor, 0.01f);
				for (const Start& t : start_) {
					Edit e = StartEdit(t.index, t.location, t.rotation, t.scale);
					e.scale = std::clamp(math::Snap(t.scale * factor, st.ScaleStep()), 0.01f, 100.f);
					out.push_back(e);
				}
				std::snprintf(readout_, sizeof readout_, "x%.2f", factor);
			}

			if (!out.empty()) {
				if (!pushed_) {
					pushed_ = true;
					Run([] { BeginEdit(); }); // One undo step for the whole drag, taken when it first changes something
				}
				Run([out] { SetMany(out); });
			}
			build(); // The pivot moved
		}

		// --- Drawing
		ImDrawList* dl = ImGui::GetBackgroundDrawList();
		const Handle active = drag_ ? handle_ : hover_;
		auto color = [&](int k, Handle hh) { return active == hh ? kHot : kAxisColor[k]; };
		auto thick = [&](Handle hh) { return active == hh ? 5.f : 3.f; };

		if (st.tool == Tool::Rotate) {
			for (int k = 0; k < 3; ++k) {
				const ImU32 c = color(k, AxisHandle(k));
				for (int i = 0; i < kRingSteps; ++i) {
					if (!f.ringOk[k][i] || !f.ringOk[k][i + 1]) continue;
					const bool front = f.ringFront[k][i] && f.ringFront[k][i + 1];
					dl->AddLine(f.ring[k][i], f.ring[k][i + 1], front ? c : WithAlpha(c, 45), front ? thick(AxisHandle(k)) : 1.5f);
				}
			}
		} else {
			if (st.tool == Tool::Translate)
				for (int n = 0; n < 3; ++n) {
					ImVec2 q[4];
					if (!PlaneQuad(f, n, q)) continue;
					const Handle ph = PlaneHandle(n);
					dl->AddConvexPolyFilled(q, 4, WithAlpha(color(n, ph), active == ph ? 170 : 80));
					dl->AddPolyline(q, 4, color(n, ph), ImDrawFlags_Closed, 1.5f);
				}
			for (int k = 0; k < 3; ++k) {
				if (!f.tipOk[k]) continue;
				const Handle ah = AxisHandle(k);
				const ImU32 c = color(k, ah);
				const float dx = f.tip[k].x - f.o.x, dy = f.tip[k].y - f.o.y, len = std::max(std::hypot(dx, dy), 1.f);
				const ImVec2 dir{dx / len, dy / len}, perp{-dir.y, dir.x};
				dl->AddLine(f.o, f.tip[k], c, thick(ah));
				if (st.tool == Tool::Translate)
					dl->AddTriangleFilled({f.tip[k].x + dir.x * 14.f, f.tip[k].y + dir.y * 14.f}, {f.tip[k].x + perp.x * 5.f, f.tip[k].y + perp.y * 5.f},
										  {f.tip[k].x - perp.x * 5.f, f.tip[k].y - perp.y * 5.f}, c);
				else
					dl->AddRectFilled({f.tip[k].x - 5.f, f.tip[k].y - 5.f}, {f.tip[k].x + 5.f, f.tip[k].y + 5.f}, c);
			}
			const ImU32 cc = active == Handle::Center ? kHot : IM_COL32(255, 255, 255, 230);
			if (st.tool == Tool::Scale)
				dl->AddRectFilled({f.o.x - 6.f, f.o.y - 6.f}, {f.o.x + 6.f, f.o.y + 6.f}, cc);
			else
				dl->AddCircle(f.o, 7.f, cc, 0, 2.f);
		}

		if (drag_ && readout_[0]) {
			const ImVec2 size = ImGui::CalcTextSize(readout_), at{m.x + 18.f, m.y + 18.f};
			dl->AddRectFilled({at.x - 4.f, at.y - 2.f}, {at.x + size.x + 4.f, at.y + size.y + 2.f}, IM_COL32(15, 15, 20, 210), 3.f);
			dl->AddText(at, IM_COL32(255, 235, 140, 255), readout_);
		}

		return hover_ != Handle::None || drag_;
	}
}