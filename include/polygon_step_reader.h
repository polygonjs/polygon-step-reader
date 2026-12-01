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
 *
 * Layout version 2 adds the exchange table: a flat description of the file's bodies in plain C arrays of numbers
 * (polygon_step_reader_table_read and polygon_step_reader_table_free). The library makes no decision about the
 * host's own model: it reports what OCCT read, and the host decides what to build from it. Layout version 3 adds a
 * radius to the surface and curve rows, and gives the numbers of cylinders, spheres and circles.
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

#define POLYGON_STEP_READER_LAYOUT_VERSION 3
#define POLYGON_STEP_READER_MESSAGE_BYTES 256
#define POLYGON_STEP_READER_UNIT_NAME_BYTES 64
#define POLYGON_STEP_READER_VERSION_BYTES 32

/* Why a call did not complete. Values are stable: a new one is added at the end. */
enum PolygonStepReaderError {
    POLYGON_STEP_READER_ERROR_NONE = 0,             /* the file was read */
    POLYGON_STEP_READER_ERROR_ARGUMENT = 1,         /* a null pointer, or no bytes */
    POLYGON_STEP_READER_ERROR_READ = 2,             /* OCCT's STEP reader refused the file */
    POLYGON_STEP_READER_ERROR_NO_SHAPE = 3,         /* the file was read, but no shape came out of it */
    POLYGON_STEP_READER_ERROR_OCCT_EXCEPTION = 4,   /* OCCT raised an exception; the message names it */
    POLYGON_STEP_READER_ERROR_OTHER_EXCEPTION = 5,  /* another C++ exception */
    POLYGON_STEP_READER_ERROR_CANCELLED = 6         /* the host set its cancel flag during the read */
};

/*
 * What OCCT reports about one file, for a read back check. Every count is of distinct shapes (OCCT's
 * TopExp::MapShapes), so an edge two faces share counts once. OCCT adds a degenerate edge at each pole of a sphere,
 * which this count includes.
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

/* ---- The exchange table (layout version 3) ---------------------------------------------------------------------- */

/* A body's type. A solid is closed; a sheet is a shell or faces that close nothing. */
enum PolygonStepReaderBodyType {
    POLYGON_STEP_READER_BODY_SOLID = 0,
    POLYGON_STEP_READER_BODY_SHEET = 1
};

/* The type of a face's surface. Numbers are given for a plane, a cylinder and a sphere, in this layout. */
enum PolygonStepReaderSurfaceType {
    POLYGON_STEP_READER_SURFACE_NONE = 0,              /* no surface: the face holds only triangles (tessellated) */
    POLYGON_STEP_READER_SURFACE_PLANE = 1,
    POLYGON_STEP_READER_SURFACE_CYLINDER = 2,
    POLYGON_STEP_READER_SURFACE_CONE = 3,
    POLYGON_STEP_READER_SURFACE_SPHERE = 4,
    POLYGON_STEP_READER_SURFACE_TORUS = 5,
    POLYGON_STEP_READER_SURFACE_BSPLINE = 6,
    POLYGON_STEP_READER_SURFACE_BEZIER = 7,
    POLYGON_STEP_READER_SURFACE_REVOLUTION = 8,
    POLYGON_STEP_READER_SURFACE_LINEAR_EXTRUSION = 9,
    POLYGON_STEP_READER_SURFACE_OFFSET = 10,
    POLYGON_STEP_READER_SURFACE_OTHER = 11             /* any other OCCT surface type */
};

/* The type of an edge's 3D curve. Numbers are given for a line and a circle, in this layout. */
enum PolygonStepReaderCurveType {
    POLYGON_STEP_READER_CURVE_NONE = 0,                /* no 3D curve, as at a degenerated edge */
    POLYGON_STEP_READER_CURVE_LINE = 1,
    POLYGON_STEP_READER_CURVE_CIRCLE = 2,
    POLYGON_STEP_READER_CURVE_ELLIPSE = 3,
    POLYGON_STEP_READER_CURVE_PARABOLA = 4,
    POLYGON_STEP_READER_CURVE_HYPERBOLA = 5,
    POLYGON_STEP_READER_CURVE_BSPLINE = 6,
    POLYGON_STEP_READER_CURVE_BEZIER = 7,
    POLYGON_STEP_READER_CURVE_OFFSET = 8,
    POLYGON_STEP_READER_CURVE_OTHER = 9                /* any other OCCT curve type */
};

/* What the host passes to a read. */
typedef struct PolygonStepReaderOptions {
    /* The host sets *cancel to a value other than 0 to stop the read; read by OCCT's progress indicator during the
       transfer. May be null. */
    const volatile int32_t* cancel;
} PolygonStepReaderOptions;

/* The file as a whole. Every number of the table is in the file's own length unit: OCCT multiplies nothing. */
typedef struct PolygonStepReaderTableHeader {
    uint32_t layoutVersion;           /* POLYGON_STEP_READER_LAYOUT_VERSION */
    int32_t  padding;
    double   lengthUnitInMillimetres; /* the file's length unit, as OCCT computes it from the file */
    int64_t  looseEdges;              /* edges on no face: a wire body, not described below */
    int64_t  looseVertices;           /* vertices on no edge */
    char     lengthUnitName[POLYGON_STEP_READER_UNIT_NAME_BYTES];  /* as the file names it: "centimetre", "INCH" */
    char     occtVersion[POLYGON_STEP_READER_VERSION_BYTES];
} PolygonStepReaderTableHeader;

/* A body: its shells are shells[shellFirst .. shellFirst + shellCount - 1]. */
typedef struct PolygonStepReaderBody {
    int32_t type;        /* a PolygonStepReaderBodyType */
    int32_t shellFirst;
    int32_t shellCount;
    int32_t padding;
} PolygonStepReaderBody;

/* A shell: outer, or a void inside the solid (OCCT's BRepClass3d::OuterShell tells them apart). */
typedef struct PolygonStepReaderShell {
    int32_t outer;       /* 1 for the outer shell, 0 for a void */
    int32_t faceFirst;
    int32_t faceCount;
    int32_t padding;
} PolygonStepReaderShell;

/*
 * A face, as its shell holds it. reversed is OCCT's orientation of the face in its solid: 0 when the material's
 * outward side is the surface's normal, 1 when it is the other side. The loops are read on the face turned FORWARD,
 * so each outer loop turns counter-clockwise about the surface's normal, whatever reversed says.
 */
typedef struct PolygonStepReaderFace {
    int32_t surface;     /* index into surfaces */
    int32_t reversed;
    int32_t loopFirst;
    int32_t loopCount;
    double  tolerance;   /* OCCT's tolerance of the face */
} PolygonStepReaderFace;

/* A loop: its edge uses in the order they run (OCCT's BRepTools_WireExplorer). */
typedef struct PolygonStepReaderLoop {
    int32_t edgeUseFirst;
    int32_t edgeUseCount;
    int32_t outer;       /* 1 for the face's outer loop (OCCT's BRepTools::OuterWire) */
    int32_t padding;
} PolygonStepReaderLoop;

/* An edge use: the edge, run along its curve (reversed 0) or against it (reversed 1). */
typedef struct PolygonStepReaderEdgeUse {
    int32_t edge;
    int32_t reversed;
} PolygonStepReaderEdgeUse;

/*
 * An edge, shared by the faces that use it. vertexFirst is at parameterFirst of its curve, vertexLast at
 * parameterLast. seam is 1 when a face uses the edge twice (OCCT's BRep_Tool::IsClosed on that face); degenerated
 * is OCCT's flag of an edge with no length, at a pole.
 */
typedef struct PolygonStepReaderEdge {
    int32_t curve;       /* index into curves, or -1 when the edge has no 3D curve */
    int32_t vertexFirst;
    int32_t vertexLast;
    int32_t seam;
    int32_t degenerated;
    int32_t padding;
    double  parameterFirst;
    double  parameterLast;
    double  tolerance;   /* OCCT's tolerance of the edge */
} PolygonStepReaderEdge;

typedef struct PolygonStepReaderVertex {
    double position[3];
    double tolerance;    /* OCCT's tolerance of the vertex */
} PolygonStepReaderVertex;

/*
 * A surface: its type and its placement. A plane: a point on it, its normal, its X direction. A cylinder: a point on
 * its axis, its axis, its X direction (where its u is 0), its radius. A sphere: its centre, its polar axis, its X
 * direction, its radius. Every placement is OCCT's gp_Ax3, right handed after DirectFaces. Zero for any other type.
 */
typedef struct PolygonStepReaderSurface {
    int32_t type;        /* a PolygonStepReaderSurfaceType */
    int32_t padding;
    double  location[3];
    double  axis[3];
    double  referenceDirection[3];
    double  radius;      /* a cylinder's or a sphere's; 0 for a plane */
} PolygonStepReaderSurface;

/*
 * A curve: its type and its numbers. A line: a point on it and its direction. A circle: its centre in point, its
 * normal in direction (it turns counter-clockwise about it as its parameter grows), its radius. Zero for any other
 * type.
 */
typedef struct PolygonStepReaderCurve {
    int32_t type;        /* a PolygonStepReaderCurveType */
    int32_t padding;
    double  point[3];
    double  direction[3];
    double  radius;      /* a circle's; 0 for a line */
} PolygonStepReaderCurve;

/*
 * One file's table. The library allocates the arrays and owns them until polygon_step_reader_table_free; the host
 * copies what it keeps. Every shape's location is applied by the library, so every number is in the file's world
 * placement. An instance of a part placed twice in an assembly is two bodies.
 */
typedef struct PolygonStepReaderTable {
    int32_t error;       /* a PolygonStepReaderError */
    int32_t padding;
    PolygonStepReaderTableHeader header;
    char    message[POLYGON_STEP_READER_MESSAGE_BYTES];  /* why, when error is not NONE; nul terminated */
    int64_t bodyCount;
    PolygonStepReaderBody* bodies;
    int64_t shellCount;
    PolygonStepReaderShell* shells;
    int64_t faceCount;
    PolygonStepReaderFace* faces;
    int64_t loopCount;
    PolygonStepReaderLoop* loops;
    int64_t edgeUseCount;
    PolygonStepReaderEdgeUse* edgeUses;
    int64_t edgeCount;
    PolygonStepReaderEdge* edges;
    int64_t vertexCount;
    PolygonStepReaderVertex* vertices;
    int64_t surfaceCount;
    PolygonStepReaderSurface* surfaces;
    int64_t curveCount;
    PolygonStepReaderCurve* curves;
} PolygonStepReaderTable;

/* POLYGON_STEP_READER_LAYOUT_VERSION, as the library was built. */
POLYGON_STEP_READER_API uint32_t polygon_step_reader_layout_version(void);

/* The OCCT version linked inside the library, such as "8.0.2". A static string. */
POLYGON_STEP_READER_API const char* polygon_step_reader_occt_version(void);

/*
 * Reads a STEP file from its bytes (no path is opened), checks the shape and measures it. Fills every field of
 * result, and returns result->error. Not safe to call from two threads at once: OCCT's reader keeps global settings.
 */
POLYGON_STEP_READER_API int32_t polygon_step_reader_check(const uint8_t* bytes, uint64_t byteCount, PolygonStepReaderCheck* result);

/*
 * Reads a STEP file from its bytes in the file's own length unit, and fills table. Returns table->error. options may
 * be null. On every return but ARGUMENT with a null table, table must be given to polygon_step_reader_table_free.
 * Not safe to call from two threads at once.
 */
POLYGON_STEP_READER_API int32_t polygon_step_reader_table_read(const uint8_t* bytes, uint64_t byteCount, const PolygonStepReaderOptions* options, PolygonStepReaderTable* table);

/* Frees the arrays of a table filled by polygon_step_reader_table_read, and empties it. A null table is ignored. */
POLYGON_STEP_READER_API void polygon_step_reader_table_free(PolygonStepReaderTable* table);

#ifdef __cplusplus
}
#endif

#endif /* POLYGON_STEP_READER_H */
