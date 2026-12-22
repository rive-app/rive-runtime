#include "rive/data_bind_path_referencer.hpp"
#include "rive/importers/data_bind_path_importer.hpp"
#include "rive/file.hpp"

using namespace rive;

DataBindPathReferencer::~DataBindPathReferencer()
{
  if (m_dataBindPath)
  {
    delete m_dataBindPath;
  }
}

void DataBindPathReferencer::copyDataBindPath(DataBindPath* dataBindPath)
{
  if (dataBindPath)
  {
    m_dataBindPath = dataBindPath->clone()->as<DataBindPath>();
    m_dataBindPath->file(dataBindPath->file());
  }
}

void DataBindPathReferencer::importDataBindPath(ImportStack& importStack)
{
  // A path decoded from the object's own record stands.
  if (m_dataBindPath != nullptr)
  {
    return;
  }
  auto dataBindPathImporter = importStack.latest<DataBindPathImporter>(
      DataBindPathBase::typeKey);
  if (dataBindPathImporter)
  {
    m_dataBindPath = dataBindPathImporter->claim();
  }
}

void DataBindPathReferencer::decodeDataBindPath(Span<const uint8_t>& value)
{
  // A damaged record can hold the path twice.
  delete m_dataBindPath;
  m_dataBindPath = new DataBindPath();
  m_dataBindPath->decodePath(value);
  m_dataBindPath->resolved(true);
}