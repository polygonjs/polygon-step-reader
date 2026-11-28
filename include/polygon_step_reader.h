/*
 * polygon_step_reader.h: the C interface of the Polygon STEP reader library.
 *
 * SPDX-License-Identifier: MIT (this header only; see LICENSE-HEADER). The library itself is LGPL 2.1 with the
 * Open CASCADE exception (see LICENSE).
 *
 * The library reads a STEP file with OCCT (Open CASCADE Technology) and reports what OCCT finds, in plain C values.
 * No OCCT type crosses this boundary, and no C++ exception leaves it.
 *
 * A host loads the library at run time, calls polygon_step_reader_layout_version first, and uses the library only
 * when the number matches POLYGON_STEP_READER_LAYOUT_VERSION of the header it was built with. Every change to a
 * struct or a call below raises that number.
 */
#ifndef POLYGON_STEP_READER_H
#define POLYGON_STEP_READER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
  #if defined(POLYGON_STEP_READER_BUILDING)
    #define POLYGON_STEP_READER_API __declspec(dllexport)
  #else
    #define POLYGON_STEP_READER_API __declspec(dllimport)
  #endif
#else
  #define POLYGON_STEP_READER_API __attribute__((visibility("default")))
#endif

#define POLYGON_STEP_READER_LAYOUT_VERSION 1
#define POLYGON_STEP_READER_MESSAGE_BYTES 256

/* Why a check did not complete. Values are stable: a new one is added at the end. */
enum PolygonStepReaderError {
    POLYGON_STEP_READER_ERROR_NONE = 0,             /* the file was read and measured */
    POLYGON_STEP_READER_ERROR_ARGUMENT = 1,         /* a null pointer, or no bytes */
    POLYGON_STEP_READER_ERROR_READ = 2,             /* OCCT's STEP reader refused the file */
    POLYGON_STEP_READER_ERROR_NO_SHAPE = 3,         /* the file was read, but no shape came out of it */
    POLYGON_STEP_READER_ERROR_OCCT_EXCEPTION = 4,   /* OCCT raised an exception; the message names it */
    POLYGON_STEP_READER_ERROR_OTHER_EXCEPTION = 5   /* another C++ exception */
};

/*
 * What OCCT reports about one file. Every count is of distinct shapes (OCCT's TopExp::MapShapes), so an edge two
 * faces share counts once. OCCT adds a degenerate edge at each pole of a sphere, which this count includes.
 */
typedef struct PolygonStepReaderCheck {
    int32_t error;                    /* a PolygonStepReaderError */
    int32_t valid;                    /* 1 when OCCT's BRepCheck_Analyzer finds the shape valid, else 0 */
    int64_t solids;
    int64_t shells;
    int64_t faces;
    int64_t edges;
    int64_t vertices;
    double  volume;                   /* OCCT's BRepGProp::VolumeProperties, in cubic length units */
    double  area;                     /* OCCT's BRepGProp::SurfaceProperties, in square length units */
    double  lengthUnitInMillimetres;  /* the length unit OCCT converted the file to: 1 is the millimetre */
    double  maxTolerance;             /* the largest vertex, edge or face tolerance after OCCT read and healed the
                                         file, in length units: above the file's own precision, OCCT widened a
                                         tolerance to cover a gap the file holds */
    char    message[POLYGON_STEP_READER_MESSAGE_BYTES];  /* why, when error is not NONE; nul terminated */
} PolygonStepReaderCheck;

/* POLYGON_STEP_READER_LAYOUT_VERSION, as the library was built. */
POLYGON_STEP_READER_API uint32_t polygon_step_reader_layout_version(void);

/* The OCCT version linked inside the library, such as "8.0.2". A static string. */
POLYGON_STEP_READER_API const char* polygon_step_reader_occt_version(void);

/*
 * Reads a STEP file from its bytes (no path is opened), checks the shape and measures it. Fills every field of
 * result, and returns result->error. Not safe to call from two threads at once: OCCT's reader keeps global settings.
 */
POLYGON_STEP_READER_API int32_t polygon_step_reader_check(const uint8_t* bytes, uint64_t byteCount, PolygonStepReaderCheck* result);

#ifdef __cplusplus
}
#endif

#endif /* POLYGON_STEP_READER_H */
