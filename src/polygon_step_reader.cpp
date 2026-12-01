// polygon_step_reader.cpp: reads a STEP file with OCCT and reports what OCCT finds, through the C interface of
// include/polygon_step_reader.h.
//
// SPDX-License-Identifier: LGPL-2.1-only WITH OCCT-exception-1.0 (see LICENSE)
//
// Every call catches every C++ exception before it reaches the C boundary. OCC_CATCH_SIGNALS is armed in each read,
// so a signal OCCT converts to an exception (on Linux and macOS, once a host installs OCCT's handlers with
// OSD::SetSignal) is caught the same way. The library itself installs no signal handler: a handler is process wide,
// and the host owns its own crash reporting.

#include "polygon_step_reader.h"

#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d.hxx>
#include <BRepGProp.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <gp_Circ.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_Circle.hxx>
#include <Geom_ConicalSurface.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_ElementarySurface.hxx>
#include <Geom_Ellipse.hxx>
#include <Geom_Hyperbola.hxx>
#include <Geom_Line.hxx>
#include <Geom_OffsetCurve.hxx>
#include <Geom_OffsetSurface.hxx>
#include <Geom_Parabola.hxx>
#include <Geom_Plane.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <Geom_SphericalSurface.hxx>
#include <Geom_SurfaceOfLinearExtrusion.hxx>
#include <Geom_SurfaceOfRevolution.hxx>
#include <Geom_ToroidalSurface.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <Message.hxx>
#include <Message_Messenger.hxx>
#include <Message_Printer.hxx>
#include <Message_ProgressIndicator.hxx>
#include <Message_ProgressScope.hxx>
#include <STEPConstruct_UnitContext.hxx>
#include <STEPControl_Reader.hxx>
#include <ShapeProcess.hxx>
#include <Standard_ErrorHandler.hxx>
#include <Standard_Failure.hxx>
#include <Standard_Version.hxx>
#include <StepData_Factors.hxx>
#include <StepData_StepModel.hxx>
#include <StepGeom_GeomRepContextAndGlobUnitAssCtxAndGlobUncertaintyAssCtx.hxx>
#include <StepGeom_GeometricRepresentationContextAndGlobalUnitAssignedContext.hxx>
#include <StepRepr_GlobalUnitAssignedContext.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Ax3.hxx>
#include <gp_Lin.hxx>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <istream>
#include <new>
#include <streambuf>
#include <string>
#include <utility>
#include <vector>

namespace
{

// A read-only stream over the caller's bytes, so the file is never copied and no path is opened.
class BytesStreamBuffer : public std::streambuf
{
public:
  BytesStreamBuffer(const uint8_t* bytes, uint64_t byteCount)
  {
    char* begin = const_cast<char*>(reinterpret_cast<const char*>(bytes));
    setg(begin, begin, begin + byteCount);
  }

protected:
  pos_type seekoff(off_type offset, std::ios_base::seekdir direction, std::ios_base::openmode) override
  {
    char* target = nullptr;
    if (direction == std::ios_base::beg)
      target = eback() + offset;
    else if (direction == std::ios_base::cur)
      target = gptr() + offset;
    else
      target = egptr() + offset;
    if (target < eback() || target > egptr())
      return pos_type(off_type(-1));
    setg(eback(), target, egptr());
    return pos_type(target - eback());
  }

  pos_type seekpos(pos_type position, std::ios_base::openmode mode) override
  {
    return seekoff(off_type(position), std::ios_base::beg, mode);
  }
};

// OCCT reports through its default messenger, which prints to standard output. That output is the host's, so the
// library replaces OCCT's printers with this one, which keeps the first failure OCCT reports during a check for the
// result's message, and prints nothing.
class FirstFailurePrinter : public Message_Printer
{
public:
  static std::string& firstFailure()
  {
    static std::string text;
    return text;
  }

protected:
  void send(const TCollection_AsciiString& text, const Message_Gravity gravity) const override
  {
    if (gravity >= Message_Alarm && firstFailure().empty())
      firstFailure() = text.ToCString();
  }
};

void messagePrintersReplace()
{
  static bool replaced = false;
  if (replaced)
    return;
  const occ::handle<Message_Messenger>& messenger = Message::DefaultMessenger();
  messenger->ChangePrinters().Clear();
  messenger->AddPrinter(new FirstFailurePrinter());
  replaced = true;
}

void resultMessageSet(PolygonStepReaderCheck* result, int32_t error, const char* first, const char* second)
{
  result->error = error;
  std::snprintf(result->message, sizeof(result->message), "%s%s", first ? first : "", second ? second : "");
}

int64_t shapeCount(const TopoDS_Shape& shape, TopAbs_ShapeEnum type)
{
  NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> map;
  TopExp::MapShapes(shape, type, map);
  return map.Extent();
}

void checkRun(const uint8_t* bytes, uint64_t byteCount, PolygonStepReaderCheck* result)
{
  OCC_CATCH_SIGNALS

  BytesStreamBuffer  buffer(bytes, byteCount);
  std::istream       stream(&buffer);
  STEPControl_Reader reader;
  if (reader.ReadStream("polygon_step_reader", stream) != IFSelect_RetDone)
  {
    const std::string failure = FirstFailurePrinter::firstFailure();
    resultMessageSet(result, POLYGON_STEP_READER_ERROR_READ, "OCCT's STEP reader refused the file",
                     failure.empty() ? nullptr : (": " + failure).c_str());
    return;
  }
  reader.TransferRoots();
  if (reader.NbShapes() == 0)
  {
    resultMessageSet(result, POLYGON_STEP_READER_ERROR_NO_SHAPE, "no shape came out of the file", nullptr);
    return;
  }
  const TopoDS_Shape shape = reader.OneShape();
  if (shape.IsNull())
  {
    resultMessageSet(result, POLYGON_STEP_READER_ERROR_NO_SHAPE, "the file's shape is null", nullptr);
    return;
  }

  result->lengthUnitInMillimetres = reader.SystemLengthUnit();
  result->solids   = shapeCount(shape, TopAbs_SOLID);
  result->shells   = shapeCount(shape, TopAbs_SHELL);
  result->faces    = shapeCount(shape, TopAbs_FACE);
  result->edges    = shapeCount(shape, TopAbs_EDGE);
  result->vertices = shapeCount(shape, TopAbs_VERTEX);

  result->maxTolerance = std::max({BRep_Tool::MaxTolerance(shape, TopAbs_VERTEX),
                                   BRep_Tool::MaxTolerance(shape, TopAbs_EDGE),
                                   BRep_Tool::MaxTolerance(shape, TopAbs_FACE)});

  BRepCheck_Analyzer analyzer(shape);
  result->valid = analyzer.IsValid() ? 1 : 0;

  GProp_GProps volumeProperties;
  BRepGProp::VolumeProperties(shape, volumeProperties);
  result->volume = volumeProperties.Mass();

  GProp_GProps areaProperties;
  BRepGProp::SurfaceProperties(shape, areaProperties);
  result->area = areaProperties.Mass();

  result->error = POLYGON_STEP_READER_ERROR_NONE;
}

// ---- The exchange table (layout version 2) -------------------------------------------------------------------------

// Stops the transfer when the host sets its cancel flag. OCCT polls UserBreak through the progress scopes of the
// transfer and of the shape processing that runs inside it. It shows nothing.
class CancelIndicator : public Message_ProgressIndicator
{
public:
  explicit CancelIndicator(const volatile int32_t* cancel)
      : myCancel(cancel)
  {
  }

  bool UserBreak() override { return myCancel != nullptr && *myCancel != 0; }

protected:
  void Show(const Message_ProgressScope&, const bool) override {}

private:
  const volatile int32_t* myCancel;
};

// The table while it is built, copied at the end into the arrays the host frees through the library.
struct TableBuild
{
  std::vector<PolygonStepReaderBody>    bodies;
  std::vector<PolygonStepReaderShell>   shells;
  std::vector<PolygonStepReaderFace>    faces;
  std::vector<PolygonStepReaderLoop>    loops;
  std::vector<PolygonStepReaderEdgeUse> edgeUses;
  std::vector<PolygonStepReaderEdge>    edges;
  std::vector<PolygonStepReaderVertex>  vertices;
  std::vector<PolygonStepReaderSurface> surfaces;
  std::vector<PolygonStepReaderCurve>   curves;
  // Shapes by their place, orientation ignored (TopTools_ShapeMapHasher): an edge two faces share is one row.
  NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> edgeMap;
  NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> vertexMap;
};

void tableMessageSet(PolygonStepReaderTable* table, int32_t error, const char* first, const char* second)
{
  table->error = error;
  std::snprintf(table->message, sizeof(table->message), "%s%s", first ? first : "", second ? second : "");
}

void pointCopy(const gp_XYZ& from, double* to)
{
  to[0] = from.X();
  to[1] = from.Y();
  to[2] = from.Z();
}

void textCopy(char* to, size_t capacity, const char* from)
{
  std::snprintf(to, capacity, "%s", from ? from : "");
}

int32_t surfaceTypeOf(const occ::handle<Geom_Surface>& surface)
{
  if (surface.IsNull())
    return POLYGON_STEP_READER_SURFACE_NONE;
  if (surface->IsKind(STANDARD_TYPE(Geom_Plane)))
    return POLYGON_STEP_READER_SURFACE_PLANE;
  if (surface->IsKind(STANDARD_TYPE(Geom_CylindricalSurface)))
    return POLYGON_STEP_READER_SURFACE_CYLINDER;
  if (surface->IsKind(STANDARD_TYPE(Geom_ConicalSurface)))
    return POLYGON_STEP_READER_SURFACE_CONE;
  if (surface->IsKind(STANDARD_TYPE(Geom_SphericalSurface)))
    return POLYGON_STEP_READER_SURFACE_SPHERE;
  if (surface->IsKind(STANDARD_TYPE(Geom_ToroidalSurface)))
    return POLYGON_STEP_READER_SURFACE_TORUS;
  if (surface->IsKind(STANDARD_TYPE(Geom_BSplineSurface)))
    return POLYGON_STEP_READER_SURFACE_BSPLINE;
  if (surface->IsKind(STANDARD_TYPE(Geom_BezierSurface)))
    return POLYGON_STEP_READER_SURFACE_BEZIER;
  if (surface->IsKind(STANDARD_TYPE(Geom_SurfaceOfRevolution)))
    return POLYGON_STEP_READER_SURFACE_REVOLUTION;
  if (surface->IsKind(STANDARD_TYPE(Geom_SurfaceOfLinearExtrusion)))
    return POLYGON_STEP_READER_SURFACE_LINEAR_EXTRUSION;
  if (surface->IsKind(STANDARD_TYPE(Geom_OffsetSurface)))
    return POLYGON_STEP_READER_SURFACE_OFFSET;
  return POLYGON_STEP_READER_SURFACE_OTHER;
}

int32_t curveTypeOf(const occ::handle<Geom_Curve>& curve)
{
  if (curve.IsNull())
    return POLYGON_STEP_READER_CURVE_NONE;
  if (curve->IsKind(STANDARD_TYPE(Geom_Line)))
    return POLYGON_STEP_READER_CURVE_LINE;
  if (curve->IsKind(STANDARD_TYPE(Geom_Circle)))
    return POLYGON_STEP_READER_CURVE_CIRCLE;
  if (curve->IsKind(STANDARD_TYPE(Geom_Ellipse)))
    return POLYGON_STEP_READER_CURVE_ELLIPSE;
  if (curve->IsKind(STANDARD_TYPE(Geom_Parabola)))
    return POLYGON_STEP_READER_CURVE_PARABOLA;
  if (curve->IsKind(STANDARD_TYPE(Geom_Hyperbola)))
    return POLYGON_STEP_READER_CURVE_HYPERBOLA;
  if (curve->IsKind(STANDARD_TYPE(Geom_BSplineCurve)))
    return POLYGON_STEP_READER_CURVE_BSPLINE;
  if (curve->IsKind(STANDARD_TYPE(Geom_BezierCurve)))
    return POLYGON_STEP_READER_CURVE_BEZIER;
  if (curve->IsKind(STANDARD_TYPE(Geom_OffsetCurve)))
    return POLYGON_STEP_READER_CURVE_OFFSET;
  return POLYGON_STEP_READER_CURVE_OTHER;
}

// The surface a face lies on, with the face's location applied and any trim taken off. Null for a face of triangles.
occ::handle<Geom_Surface> faceSurface(const TopoDS_Face& face)
{
  occ::handle<Geom_Surface> surface;
  if (BRep_Tool::IsGeometric(face))
    surface = BRep_Tool::Surface(face);
  while (!surface.IsNull() && surface->IsKind(STANDARD_TYPE(Geom_RectangularTrimmedSurface)))
    surface = occ::down_cast<Geom_RectangularTrimmedSurface>(surface)->BasisSurface();
  return surface;
}

int32_t vertexIndex(TableBuild& build, const TopoDS_Vertex& vertex)
{
  if (vertex.IsNull())
    return -1;
  const int existing = build.vertexMap.FindIndex(vertex);
  if (existing > 0)
    return existing - 1;
  build.vertexMap.Add(vertex);
  PolygonStepReaderVertex row{};
  pointCopy(BRep_Tool::Pnt(vertex).XYZ(), row.position);
  row.tolerance = BRep_Tool::Tolerance(vertex);
  build.vertices.push_back(row);
  return static_cast<int32_t>(build.vertices.size() - 1);
}

// The edge's row, added the first time the edge is met, its curve with it. Read on the edge turned FORWARD, so its
// first vertex is at the first parameter of its curve.
int32_t edgeIndex(TableBuild& build, const TopoDS_Edge& edge)
{
  const int existing = build.edgeMap.FindIndex(edge);
  if (existing > 0)
    return existing - 1;
  build.edgeMap.Add(edge);
  const TopoDS_Edge forward = TopoDS::Edge(edge.Oriented(TopAbs_FORWARD));
  PolygonStepReaderEdge row{};
  row.curve       = -1;
  row.vertexFirst = vertexIndex(build, TopExp::FirstVertex(forward));
  row.vertexLast  = vertexIndex(build, TopExp::LastVertex(forward));
  row.degenerated = BRep_Tool::Degenerated(forward) ? 1 : 0;
  row.tolerance   = BRep_Tool::Tolerance(forward);
  double first = 0., last = 0.;
  occ::handle<Geom_Curve> curve;
  if (!row.degenerated && BRep_Tool::IsGeometric(forward))
    curve = BRep_Tool::Curve(forward, first, last);
  else
    BRep_Tool::Range(forward, first, last);
  row.parameterFirst = first;
  row.parameterLast  = last;
  while (!curve.IsNull() && curve->IsKind(STANDARD_TYPE(Geom_TrimmedCurve)))
    curve = occ::down_cast<Geom_TrimmedCurve>(curve)->BasisCurve();
  if (!curve.IsNull())
  {
    PolygonStepReaderCurve curveRow{};
    curveRow.type = curveTypeOf(curve);
    if (curveRow.type == POLYGON_STEP_READER_CURVE_LINE)
    {
      const gp_Lin line = occ::down_cast<Geom_Line>(curve)->Lin();
      pointCopy(line.Location().XYZ(), curveRow.point);
      pointCopy(line.Direction().XYZ(), curveRow.direction);
    }
    else if (curveRow.type == POLYGON_STEP_READER_CURVE_CIRCLE)
    {
      // Its gp_Ax2 is always right handed: the parameter grows counter-clockwise about its main direction.
      const gp_Circ circle = occ::down_cast<Geom_Circle>(curve)->Circ();
      pointCopy(circle.Location().XYZ(), curveRow.point);
      pointCopy(circle.Axis().Direction().XYZ(), curveRow.direction);
      curveRow.radius = circle.Radius();
    }
    build.curves.push_back(curveRow);
    row.curve = static_cast<int32_t>(build.curves.size() - 1);
  }
  build.edges.push_back(row);
  return static_cast<int32_t>(build.edges.size() - 1);
}

// One loop of a face turned FORWARD, its edge uses in the order they run. BRepTools_WireExplorer walks a valid wire
// in connection order; on a wire it cannot walk whole (it stops at a defect), the wire's own order is kept instead,
// so no edge use is dropped. A seam is an edge the face uses twice.
void loopAdd(TableBuild& build, const TopoDS_Wire& wire, const TopoDS_Face& forwardFace, bool outer)
{
  std::vector<PolygonStepReaderEdgeUse> uses;
  int expected = 0;
  for (TopExp_Explorer counter(wire, TopAbs_EDGE); counter.More(); counter.Next())
    ++expected;
  for (BRepTools_WireExplorer explorer(wire, forwardFace); explorer.More(); explorer.Next())
  {
    const TopoDS_Edge& edge = explorer.Current();
    uses.push_back({edgeIndex(build, edge), edge.Orientation() == TopAbs_REVERSED ? 1 : 0});
  }
  if (static_cast<int>(uses.size()) != expected)
  {
    uses.clear();
    for (TopExp_Explorer explorer(wire, TopAbs_EDGE); explorer.More(); explorer.Next())
    {
      const TopoDS_Edge& edge = TopoDS::Edge(explorer.Current());
      uses.push_back({edgeIndex(build, edge), edge.Orientation() == TopAbs_REVERSED ? 1 : 0});
    }
  }
  for (const PolygonStepReaderEdgeUse& use : uses)
  {
    const TopoDS_Edge& edge = TopoDS::Edge(build.edgeMap.FindKey(use.edge + 1));
    if (BRep_Tool::IsClosed(edge, forwardFace))
      build.edges[use.edge].seam = 1;
  }
  PolygonStepReaderLoop loop{};
  loop.edgeUseFirst = static_cast<int32_t>(build.edgeUses.size());
  loop.edgeUseCount = static_cast<int32_t>(uses.size());
  loop.outer        = outer ? 1 : 0;
  build.edgeUses.insert(build.edgeUses.end(), uses.begin(), uses.end());
  build.loops.push_back(loop);
}

// A face as its shell holds it: its orientation there, its surface, and its loops read on the face turned FORWARD,
// the outer loop first.
void faceAdd(TableBuild& build, const TopoDS_Face& face)
{
  const TopoDS_Face forwardFace = TopoDS::Face(face.Oriented(TopAbs_FORWARD));
  PolygonStepReaderFace row{};
  row.reversed  = face.Orientation() == TopAbs_REVERSED ? 1 : 0;
  row.tolerance = BRep_Tool::Tolerance(face);

  PolygonStepReaderSurface surfaceRow{};
  const occ::handle<Geom_Surface> surface = faceSurface(face);
  surfaceRow.type = surfaceTypeOf(surface);
  if (surfaceRow.type == POLYGON_STEP_READER_SURFACE_PLANE || surfaceRow.type == POLYGON_STEP_READER_SURFACE_CYLINDER
      || surfaceRow.type == POLYGON_STEP_READER_SURFACE_SPHERE)
  {
    const gp_Ax3 position = occ::down_cast<Geom_ElementarySurface>(surface)->Position();
    pointCopy(position.Location().XYZ(), surfaceRow.location);
    pointCopy(position.Direction().XYZ(), surfaceRow.axis);
    pointCopy(position.XDirection().XYZ(), surfaceRow.referenceDirection);
  }
  if (surfaceRow.type == POLYGON_STEP_READER_SURFACE_CYLINDER)
    surfaceRow.radius = occ::down_cast<Geom_CylindricalSurface>(surface)->Radius();
  else if (surfaceRow.type == POLYGON_STEP_READER_SURFACE_SPHERE)
    surfaceRow.radius = occ::down_cast<Geom_SphericalSurface>(surface)->Radius();
  build.surfaces.push_back(surfaceRow);
  row.surface = static_cast<int32_t>(build.surfaces.size() - 1);

  row.loopFirst = static_cast<int32_t>(build.loops.size());
  const TopoDS_Wire outerWire = BRepTools::OuterWire(forwardFace);
  if (!outerWire.IsNull())
    loopAdd(build, outerWire, forwardFace, true);
  for (TopoDS_Iterator iterator(forwardFace); iterator.More(); iterator.Next())
  {
    if (iterator.Value().ShapeType() != TopAbs_WIRE)
      continue;
    const TopoDS_Wire& wire = TopoDS::Wire(iterator.Value());
    if (!outerWire.IsNull() && wire.IsSame(outerWire))
      continue;
    loopAdd(build, wire, forwardFace, false);
  }
  row.loopCount = static_cast<int32_t>(build.loops.size()) - row.loopFirst;
  build.faces.push_back(row);
}

// A shell's faces with the orientation the solid gives them (the explorer composes the shell's orientation).
void shellAdd(TableBuild& build, const TopoDS_Shape& shell, bool outer)
{
  PolygonStepReaderShell row{};
  row.outer     = outer ? 1 : 0;
  row.faceFirst = static_cast<int32_t>(build.faces.size());
  for (TopExp_Explorer explorer(shell, TopAbs_FACE); explorer.More(); explorer.Next())
    faceAdd(build, TopoDS::Face(explorer.Current()));
  row.faceCount = static_cast<int32_t>(build.faces.size()) - row.faceFirst;
  build.shells.push_back(row);
}

void bodyAdd(TableBuild& build, int32_t type, const std::vector<std::pair<TopoDS_Shape, bool>>& shells)
{
  PolygonStepReaderBody row{};
  row.type       = type;
  row.shellFirst = static_cast<int32_t>(build.shells.size());
  for (const auto& shell : shells)
    shellAdd(build, shell.first, shell.second);
  row.shellCount = static_cast<int32_t>(build.shells.size()) - row.shellFirst;
  build.bodies.push_back(row);
}

// Every body of the shape: each solid, its outer shell first and then its voids; then each shell in no solid and each
// face in no shell, as a sheet.
void bodiesAdd(TableBuild& build, const TopoDS_Shape& shape)
{
  for (TopExp_Explorer explorer(shape, TopAbs_SOLID); explorer.More(); explorer.Next())
  {
    const TopoDS_Solid& solid = TopoDS::Solid(explorer.Current());
    const TopoDS_Shell  outer = BRepClass3d::OuterShell(solid);
    std::vector<std::pair<TopoDS_Shape, bool>> shells;
    if (!outer.IsNull())
      shells.push_back({outer, true});
    for (TopoDS_Iterator iterator(solid); iterator.More(); iterator.Next())
    {
      if (iterator.Value().ShapeType() != TopAbs_SHELL)
        continue;
      if (!outer.IsNull() && iterator.Value().IsSame(outer))
      {
        // the outer shell as the solid holds it, its orientation composed
        shells[0].first = iterator.Value();
        continue;
      }
      shells.push_back({iterator.Value(), false});
    }
    bodyAdd(build, POLYGON_STEP_READER_BODY_SOLID, shells);
  }
  for (TopExp_Explorer explorer(shape, TopAbs_SHELL, TopAbs_SOLID); explorer.More(); explorer.Next())
    bodyAdd(build, POLYGON_STEP_READER_BODY_SHEET, {{explorer.Current(), true}});
  for (TopExp_Explorer explorer(shape, TopAbs_FACE, TopAbs_SHELL); explorer.More(); explorer.Next())
  {
    PolygonStepReaderBody row{};
    row.type       = POLYGON_STEP_READER_BODY_SHEET;
    row.shellFirst = static_cast<int32_t>(build.shells.size());
    PolygonStepReaderShell shell{};
    shell.outer     = 1;
    shell.faceFirst = static_cast<int32_t>(build.faces.size());
    faceAdd(build, TopoDS::Face(explorer.Current()));
    shell.faceCount = 1;
    build.shells.push_back(shell);
    row.shellCount = 1;
    build.bodies.push_back(row);
  }
}

template <typename T>
T* arrayCopy(const std::vector<T>& from, int64_t* count)
{
  *count = static_cast<int64_t>(from.size());
  if (from.empty())
    return nullptr;
  T* to = static_cast<T*>(std::malloc(sizeof(T) * from.size()));
  if (to == nullptr)
    throw std::bad_alloc();
  std::memcpy(to, from.data(), sizeof(T) * from.size());
  return to;
}

// The file's length unit in millimetres, read from its first representation context that assigns units, as OCCT
// computes it during the transfer: STEPConstruct_UnitContext::ComputeFactors gives lengthFactor = parameter * 1000 /
// the system unit, so with a system unit of 1 it is parameter * 1000, the same product the transfer computes.
double fileLengthUnitInMillimetres(const occ::handle<StepData_StepModel>& model)
{
  if (model.IsNull())
    return 0.;
  for (int index = 1; index <= model->NbEntities(); ++index)
  {
    const occ::handle<Standard_Transient>& entity = model->Value(index);
    occ::handle<StepRepr_GlobalUnitAssignedContext> context;
    if (entity->IsKind(STANDARD_TYPE(StepGeom_GeomRepContextAndGlobUnitAssCtxAndGlobUncertaintyAssCtx)))
      context = occ::down_cast<StepGeom_GeomRepContextAndGlobUnitAssCtxAndGlobUncertaintyAssCtx>(entity)->GlobalUnitAssignedContext();
    else if (entity->IsKind(STANDARD_TYPE(StepGeom_GeometricRepresentationContextAndGlobalUnitAssignedContext)))
      context = occ::down_cast<StepGeom_GeometricRepresentationContextAndGlobalUnitAssignedContext>(entity)->GlobalUnitAssignedContext();
    if (context.IsNull())
      continue;
    StepData_Factors factors;
    factors.SetCascadeUnit(1.);
    STEPConstruct_UnitContext unitContext;
    unitContext.ComputeFactors(context, factors);
    if (unitContext.LengthDone())
      return unitContext.LengthFactor();
  }
  return 0.;
}

void tableRead(const uint8_t* bytes, uint64_t byteCount, const PolygonStepReaderOptions* options, PolygonStepReaderTable* table)
{
  OCC_CATCH_SIGNALS

  BytesStreamBuffer  buffer(bytes, byteCount);
  std::istream       stream(&buffer);
  STEPControl_Reader reader;
  if (reader.ReadStream("polygon_step_reader", stream) != IFSelect_RetDone)
  {
    const std::string failure = FirstFailurePrinter::firstFailure();
    tableMessageSet(table, POLYGON_STEP_READER_ERROR_READ, "OCCT's STEP reader refused the file",
                    failure.empty() ? nullptr : (": " + failure).c_str());
    return;
  }

  // The file's own unit, told to OCCT as the system unit (STEPControl_Reader::SetSystemLengthUnit): the transfer's
  // length factor for a representation in that unit is then that number divided by itself, exactly 1, so every
  // coordinate is the file's text read once and nothing is multiplied.
  const double unitInMillimetres = fileLengthUnitInMillimetres(reader.StepModel());
  if (unitInMillimetres > 0.)
    reader.SetSystemLengthUnit(unitInMillimetres);
  NCollection_Sequence<TCollection_AsciiString> lengthNames, angleNames, solidAngleNames;
  reader.FileUnits(lengthNames, angleNames, solidAngleNames);
  if (!lengthNames.IsEmpty())
    textCopy(table->header.lengthUnitName, sizeof(table->header.lengthUnitName), lengthNames.First().ToCString());

  // The healing, set explicitly rather than left to the reader's default (FixShape alone): FixShape, DirectFaces and
  // FixWireGaps on; every operator that changes a surface's type, splits, drops or merges stays off.
  ShapeProcess::OperationsFlags flags;
  flags.set(ShapeProcess::Operation::FixShape);
  flags.set(ShapeProcess::Operation::DirectFaces);
  flags.set(ShapeProcess::Operation::FixWireGaps);
  reader.SetShapeProcessFlags(flags);

  occ::handle<CancelIndicator> indicator = new CancelIndicator(options != nullptr ? options->cancel : nullptr);
  reader.TransferRoots(indicator->Start());
  if (indicator->UserBreak())
  {
    tableMessageSet(table, POLYGON_STEP_READER_ERROR_CANCELLED, "the read was cancelled", nullptr);
    return;
  }
  if (reader.NbShapes() == 0)
  {
    tableMessageSet(table, POLYGON_STEP_READER_ERROR_NO_SHAPE, "no shape came out of the file", nullptr);
    return;
  }
  const TopoDS_Shape shape = reader.OneShape();
  if (shape.IsNull())
  {
    tableMessageSet(table, POLYGON_STEP_READER_ERROR_NO_SHAPE, "the file's shape is null", nullptr);
    return;
  }
  table->header.lengthUnitInMillimetres = reader.SystemLengthUnit();

  TableBuild build;
  bodiesAdd(build, shape);
  for (TopExp_Explorer explorer(shape, TopAbs_EDGE, TopAbs_FACE); explorer.More(); explorer.Next())
    ++table->header.looseEdges;
  for (TopExp_Explorer explorer(shape, TopAbs_VERTEX, TopAbs_EDGE); explorer.More(); explorer.Next())
    ++table->header.looseVertices;

  table->bodies   = arrayCopy(build.bodies, &table->bodyCount);
  table->shells   = arrayCopy(build.shells, &table->shellCount);
  table->faces    = arrayCopy(build.faces, &table->faceCount);
  table->loops    = arrayCopy(build.loops, &table->loopCount);
  table->edgeUses = arrayCopy(build.edgeUses, &table->edgeUseCount);
  table->edges    = arrayCopy(build.edges, &table->edgeCount);
  table->vertices = arrayCopy(build.vertices, &table->vertexCount);
  table->surfaces = arrayCopy(build.surfaces, &table->surfaceCount);
  table->curves   = arrayCopy(build.curves, &table->curveCount);
  table->error    = POLYGON_STEP_READER_ERROR_NONE;
}

void tableArraysFree(PolygonStepReaderTable* table)
{
  std::free(table->bodies);
  std::free(table->shells);
  std::free(table->faces);
  std::free(table->loops);
  std::free(table->edgeUses);
  std::free(table->edges);
  std::free(table->vertices);
  std::free(table->surfaces);
  std::free(table->curves);
}

// An empty table at this layout, its header's fixed fields filled.
void tableReset(PolygonStepReaderTable* table)
{
  std::memset(table, 0, sizeof(*table));
  table->header.layoutVersion = POLYGON_STEP_READER_LAYOUT_VERSION;
  textCopy(table->header.occtVersion, sizeof(table->header.occtVersion), OCC_VERSION_COMPLETE);
}

// The table after an exception: its arrays freed, the error and its message kept.
void tableFailureSet(PolygonStepReaderTable* table, int32_t error, const char* first, const char* second)
{
  tableArraysFree(table);
  tableReset(table);
  tableMessageSet(table, error, first, second);
}

} // namespace

extern "C" POLYGON_STEP_READER_API uint32_t polygon_step_reader_layout_version(void)
{
  return POLYGON_STEP_READER_LAYOUT_VERSION;
}

extern "C" POLYGON_STEP_READER_API const char* polygon_step_reader_occt_version(void)
{
  return OCC_VERSION_COMPLETE;
}

extern "C" POLYGON_STEP_READER_API int32_t polygon_step_reader_check(const uint8_t*          bytes,
                                                                     uint64_t                byteCount,
                                                                     PolygonStepReaderCheck* result)
{
  if (result == nullptr)
    return POLYGON_STEP_READER_ERROR_ARGUMENT;
  std::memset(result, 0, sizeof(*result));
  if (bytes == nullptr || byteCount == 0)
  {
    resultMessageSet(result, POLYGON_STEP_READER_ERROR_ARGUMENT, "no bytes to read", nullptr);
    return result->error;
  }
  try
  {
    messagePrintersReplace();
    FirstFailurePrinter::firstFailure().clear();
    checkRun(bytes, byteCount, result);
  }
  catch (const Standard_Failure& failure)
  {
    std::memset(result, 0, sizeof(*result));
    resultMessageSet(result, POLYGON_STEP_READER_ERROR_OCCT_EXCEPTION, failure.ExceptionType(), failure.what()[0] ? ": " : "");
    const size_t used = std::strlen(result->message);
    std::snprintf(result->message + used, sizeof(result->message) - used, "%s", failure.what());
  }
  catch (const std::exception& exception)
  {
    std::memset(result, 0, sizeof(*result));
    resultMessageSet(result, POLYGON_STEP_READER_ERROR_OTHER_EXCEPTION, "C++ exception: ", exception.what());
  }
  catch (...)
  {
    std::memset(result, 0, sizeof(*result));
    resultMessageSet(result, POLYGON_STEP_READER_ERROR_OTHER_EXCEPTION, "unknown C++ exception", nullptr);
  }
  return result->error;
}

extern "C" POLYGON_STEP_READER_API int32_t polygon_step_reader_table_read(const uint8_t*                  bytes,
                                                                          uint64_t                        byteCount,
                                                                          const PolygonStepReaderOptions* options,
                                                                          PolygonStepReaderTable*         table)
{
  if (table == nullptr)
    return POLYGON_STEP_READER_ERROR_ARGUMENT;
  tableReset(table);
  if (bytes == nullptr || byteCount == 0)
  {
    tableMessageSet(table, POLYGON_STEP_READER_ERROR_ARGUMENT, "no bytes to read", nullptr);
    return table->error;
  }
  try
  {
    messagePrintersReplace();
    FirstFailurePrinter::firstFailure().clear();
    tableRead(bytes, byteCount, options, table);
  }
  catch (const Standard_Failure& failure)
  {
    tableFailureSet(table, POLYGON_STEP_READER_ERROR_OCCT_EXCEPTION, failure.ExceptionType(), failure.what()[0] ? ": " : "");
    const size_t used = std::strlen(table->message);
    std::snprintf(table->message + used, sizeof(table->message) - used, "%s", failure.what());
  }
  catch (const std::exception& exception)
  {
    tableFailureSet(table, POLYGON_STEP_READER_ERROR_OTHER_EXCEPTION, "C++ exception: ", exception.what());
  }
  catch (...)
  {
    tableFailureSet(table, POLYGON_STEP_READER_ERROR_OTHER_EXCEPTION, "unknown C++ exception", nullptr);
  }
  return table->error;
}

extern "C" POLYGON_STEP_READER_API void polygon_step_reader_table_free(PolygonStepReaderTable* table)
{
  if (table == nullptr)
    return;
  tableArraysFree(table);
  tableReset(table);
}
