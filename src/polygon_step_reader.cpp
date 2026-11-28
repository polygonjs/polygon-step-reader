// polygon_step_reader.cpp: reads a STEP file with OCCT and reports what OCCT finds, through the C interface of
// include/polygon_step_reader.h.
//
// SPDX-License-Identifier: LGPL-2.1-only WITH OCCT-exception-1.0 (see LICENSE)
//
// Every call catches every C++ exception before it reaches the C boundary. OCC_CATCH_SIGNALS is armed in the check,
// so a signal OCCT converts to an exception (on Linux and macOS, once a host installs OCCT's handlers with
// OSD::SetSignal) is caught the same way. The library itself installs no signal handler: a handler is process wide,
// and the host owns its own crash reporting.

#include "polygon_step_reader.h"

#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <Message.hxx>
#include <Message_Messenger.hxx>
#include <Message_Printer.hxx>
#include <STEPControl_Reader.hxx>
#include <Standard_ErrorHandler.hxx>
#include <Standard_Failure.hxx>
#include <Standard_Version.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS_Shape.hxx>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <istream>
#include <streambuf>
#include <string>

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
