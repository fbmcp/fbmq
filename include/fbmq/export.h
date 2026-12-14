// Author: Ioannis Brant-Ioannidis

// Symbol export control for the static and the shared library.

#ifndef FBMQ_INCLUDE_FBMQ_EXPORT_H_
#define FBMQ_INCLUDE_FBMQ_EXPORT_H_

#if defined(_WIN32)
#if defined(FBMQ_BUILDING_LIBRARY)
#define FBMQ_API __declspec(dllexport)
#elif defined(FBMQ_SHARED)
#define FBMQ_API __declspec(dllimport)
#else
#define FBMQ_API
#endif
#else
#define FBMQ_API __attribute__((visibility("default")))
#endif

#endif  // FBMQ_INCLUDE_FBMQ_EXPORT_H_
