#include "rive/data_bind/data_bind_path.hpp"
#include "rive/importers/data_bind_path_importer.hpp"
#include "rive/file.hpp"

using namespace rive;

DataBindPathImporter::DataBindPathImporter(DataBindPath* obj)
    : m_dataBindPath(obj)
{}

DataBindPathImporter::~DataBindPathImporter()
{
  // A bind may target a path nothing claimed, so it lasts as long as the file.
  if (m_dataBindPath != nullptr)
  {
    m_dataBindPath->file()->m_unowned.emplace_back(m_dataBindPath);
  }
}

DataBindPath* DataBindPathImporter::claim()
{
  auto path = m_dataBindPath;
  m_dataBindPath = nullptr;
  return path;
}