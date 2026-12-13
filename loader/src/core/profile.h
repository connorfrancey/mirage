#pragma once
#include <cstddef>

// Unified profiler instrumentation front end (one macro family for both the in-process recorder and Tracy):
//
//   PROF_ZONE("name")             times the rest of the enclosing scope, under a fixed name
//   PROF_ZONE_NAMED(str, len)     the same, named at run time (a module's name); the text is copied
//   PROF_FRAME()                  end of a presented frame (the menu's EndScene on the back buffer)
//   PROF_FRAME_NAMED("name")      end of another kind of frame (an engine tick); the name must be a string literal
//   PROF_PLOT("name", value)      a value over time (scheduler work, ...)
//   PROF_THREAD("name")           names the calling thread in the profiler (once per thread is enough)
//
// In-process recorder (`core/profiler/recorder.h`): always compiled in non-minimal builds; disabled fast path is a
// single relaxed atomic load + predicted branch (~1 ns). Tracy (`MIRAGE_TRACY=1`, `mirage build --tracy`) runs in
// parallel when enabled.
#ifndef MIRAGE_TRACY
#define MIRAGE_TRACY 0
#endif

#ifndef MIRAGE_MINIMAL
#define MIRAGE_MINIMAL 0
#endif

#if !MIRAGE_MINIMAL
#include "core/profiler/recorder.h"
#endif

namespace prof
{
	inline constexpr bool kEnabled = MIRAGE_TRACY != 0;

	// Starts the profiler's threads (menu thread, not DllMain: the loader lock) and stops them before the DLL unloads.
	// Zones only record between the two; outside them they do nothing. No-ops in a build without Tracy.
	void Start();
	void Stop();
	bool Running();
}

#define MIRAGE_PROF_CAT2(a, b) a##b
#define MIRAGE_PROF_CAT(a, b) MIRAGE_PROF_CAT2(a, b)
#define MIRAGE_PROF_VAR MIRAGE_PROF_CAT(mirage_prof_zone_, __LINE__) // Nested zones don't shadow each other
#define MIRAGE_PROF_REC_VAR MIRAGE_PROF_CAT(mirage_prof_rec_, __LINE__)

#if !MIRAGE_MINIMAL
#define MIRAGE_REC_ZONE(name) ::prof::recorder::ScopedZone MIRAGE_PROF_REC_VAR(name)
#define MIRAGE_REC_ZONE_NAMED(str, len) ::prof::recorder::ScopedZone MIRAGE_PROF_REC_VAR(str, len)
#define MIRAGE_REC_FRAME()                                                                                               \
	do { if (::prof::recorder::Active()) ::prof::recorder::RecordFrame(::prof::recorder::FrameTrack::Render); } while (0)
#define MIRAGE_REC_FRAME_NAMED(name)                                                                                     \
	do { if (::prof::recorder::Active()) ::prof::recorder::RecordFrameNamed(name); } while (0)
#else
#define MIRAGE_REC_ZONE(name) ((void)0)
#define MIRAGE_REC_ZONE_NAMED(str, len) ((void)0)
#define MIRAGE_REC_FRAME() ((void)0)
#define MIRAGE_REC_FRAME_NAMED(name) ((void)0)
#endif

#if MIRAGE_TRACY
#include <tracy/Tracy.hpp>

#define PROF_ZONE(name)                                                                                                  \
	MIRAGE_REC_ZONE(name);                                                                                               \
	ZoneNamedN(MIRAGE_PROF_VAR, name, ::prof::Running())
#define PROF_ZONE_NAMED(str, len)                                                                                        \
	MIRAGE_REC_ZONE_NAMED(str, len);                                                                                     \
	ZoneNamed(MIRAGE_PROF_VAR, ::prof::Running());                                                                       \
	if (MIRAGE_PROF_VAR.IsActive()) MIRAGE_PROF_VAR.Name(str, len)
#define PROF_FRAME()                                                                                                     \
	do { MIRAGE_REC_FRAME(); if (::prof::Running()) FrameMark; } while (0)
#define PROF_FRAME_NAMED(name)                                                                                           \
	do { MIRAGE_REC_FRAME_NAMED(name); if (::prof::Running()) FrameMarkNamed(name); } while (0)
#define PROF_PLOT(name, value)                                                                                           \
	do { if (::prof::Running()) TracyPlot(name, value); } while (0)
#define PROF_THREAD(name)                                                                                                \
	do { static thread_local bool mirage_prof_named = false;                                                             \
	     if (!mirage_prof_named && ::prof::Running()) { mirage_prof_named = true; tracy::SetThreadName(name); } } while (0)
#else
#define PROF_ZONE(name) MIRAGE_REC_ZONE(name)
#define PROF_ZONE_NAMED(str, len) MIRAGE_REC_ZONE_NAMED(str, len)
#define PROF_FRAME() MIRAGE_REC_FRAME()
#define PROF_FRAME_NAMED(name) MIRAGE_REC_FRAME_NAMED(name)
#define PROF_PLOT(name, value) ((void)0)
#define PROF_THREAD(name) ((void)0)
#endif
