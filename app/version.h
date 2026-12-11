// AirProc's version, shown on the About page, by --version and at start-up.
// Raise it with each release.  The commit is filled in by CMake from git; a
// hand build can pass -DAIRPROC_COMMIT=\"abc1234\".
#pragma once
#define AIRPROC_VERSION "0.2.0"
#ifndef AIRPROC_COMMIT
#define AIRPROC_COMMIT ""
#endif
#define AIRPROC_SOURCE_URL "https://github.com/itconor/airproc"
