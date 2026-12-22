/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/process_scene.hpp"

// A scene's child as a process of this executable, over a named pipe.
#if defined(RIVE_PROCESS_SCENE) && defined(_WIN32)
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>
#include <windows.h>

namespace rive::cmd
{
namespace
{
// A frame usually crosses in one write.
constexpr DWORD kPipeBytes = 4 << 20;
// Where a child finds the handle of its end of the pipe.
constexpr const wchar_t* kPipeVariable = L"RIVE_SCENE_PIPE";

std::vector<std::string>& childArguments()
{
  static std::vector<std::string> arguments{kSceneChildArgument};
  return arguments;
}

std::wstring wide(const std::string& text)
{
  int size = static_cast<int>(text.size());
  std::wstring made(
      MultiByteToWideChar(CP_UTF8, 0, text.data(), size, nullptr, 0),
      0);
  MultiByteToWideChar(
      CP_UTF8,
      0,
      text.data(),
      size,
      made.data(),
      static_cast<int>(made.size()));
  return made;
}

// Quoted as CommandLineToArgvW takes it apart.
void appendArgument(std::wstring& line, const std::wstring& argument)
{
  line += line.empty() ? L"\"" : L" \"";
  size_t slashes = 0;
  for (wchar_t letter : argument)
  {
    if (letter == L'"')
    {
      line.append(slashes + 1, L'\\');
    }
    slashes = letter == L'\\' ? slashes + 1 : 0;
    line += letter;
  }
  line.append(slashes, L'\\');
  line += L'"';
}

// Every child is in it and only the host holds it, so a host that ends,
// however it does, takes its children with it.
HANDLE hostJob()
{
  static HANDLE job = [] {
    HANDLE made = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation
        .LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (made != nullptr && !SetInformationJobObject(
                               made,
                               JobObjectExtendedLimitInformation,
                               &limits,
                               sizeof(limits)))
    {
      CloseHandle(made);
      made = nullptr;
    }
    return made;
  }();
  return job;
}

// A read or a write of the pipe, which its event says the end of.
struct Operation : OVERLAPPED
{
  Operation() : OVERLAPPED{}
  {
    hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  }
  ~Operation() { CloseHandle(hEvent); }
  // Begun, and not yet seen to end.
  bool pending = false;
};

// Whether what began came to its end, waiting for it, though no longer than
// gone takes to be signaled.
bool finish(
    HANDLE pipe,
    BOOL began,
    OVERLAPPED& operation,
    DWORD& moved,
    HANDLE gone = nullptr)
{
  if (!began)
  {
    if (GetLastError() != ERROR_IO_PENDING)
    {
      return false;
    }
    HANDLE either[] = {operation.hEvent, gone};
    if (gone != nullptr &&
        WaitForMultipleObjects(2, either, FALSE, INFINITE) != WAIT_OBJECT_0)
    {
      CancelIoEx(pipe, &operation);
    }
  }
  return GetOverlappedResult(pipe, &operation, &moved, TRUE) != 0;
}

bool writeAllTo(
    HANDLE pipe,
    OVERLAPPED& writing,
    const SceneLink::Bytes* parts,
    size_t count,
    HANDLE gone = nullptr)
{
  for (size_t i = 0; i < count; i++)
  {
    // An empty write would wake the other end for nothing.
    if (parts[i].size == 0)
    {
      continue;
    }
    BOOL began = WriteFile(
        pipe,
        parts[i].data,
        static_cast<DWORD>(parts[i].size),
        nullptr,
        &writing);
    DWORD wrote;
    if (!finish(pipe, began, writing, wrote, gone))
    {
      return false;
    }
  }
  return true;
}

// Either end of the pipe, as the interface its end is, closing it.
template <typename End> class OverPipe : public End
{
public:
  explicit OverPipe(HANDLE pipe)
      : m_pipe(pipe)
      , m_timer(CreateWaitableTimerExW(
            nullptr,
            nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
            TIMER_ALL_ACCESS))
  {}

  ~OverPipe() override
  {
    // What is still under way writes to these when it ends.
    CancelIoEx(m_pipe, nullptr);
    for (Operation* operation : {&m_reading, &m_writing})
    {
      DWORD moved;
      if (operation->pending)
      {
        GetOverlappedResult(m_pipe, operation, &moved, TRUE);
      }
    }
    CloseHandle(m_pipe);
    if (m_timer != nullptr)
    {
      CloseHandle(m_timer);
    }
  }

  ptrdiff_t read(uint8_t* into, size_t room) override
  {
    DWORD ready = 0, got = 0;
    if (m_reading.pending)
    {
      // An empty read still under way says there is nothing yet.
      if (!HasOverlappedIoCompleted(&m_reading))
      {
        return -1;
      }
      GetOverlappedResult(m_pipe, &m_reading, &got, TRUE);
      m_reading.pending = false;
    }
    if (!PeekNamedPipe(m_pipe, nullptr, 0, nullptr, &ready, nullptr))
    {
      return 0;
    }
    if (ready == 0)
    {
      return -1;
    }
    room = std::min<size_t>(room, ready);
    BOOL began = ReadFile(
        m_pipe,
        into,
        static_cast<DWORD>(room),
        nullptr,
        &m_reading);
    return finish(m_pipe, began, m_reading, got) ? got : 0;
  }

  ptrdiff_t write(const uint8_t* from, size_t size) override
  {
    if (m_writing.pending)
    {
      if (!HasOverlappedIoCompleted(&m_writing))
      {
        return 0;
      }
      m_writing.pending = false;
      DWORD wrote;
      if (!GetOverlappedResult(m_pipe, &m_writing, &wrote, FALSE))
      {
        return -1;
      }
    }
    // A write the other end has no room for keeps its bytes until it has,
    // and the caller's are not ours to keep.
    m_held.assign(from, from + size);
    if (!WriteFile(
            m_pipe,
            m_held.data(),
            static_cast<DWORD>(size),
            nullptr,
            &m_writing))
    {
      if (GetLastError() != ERROR_IO_PENDING)
      {
        return -1;
      }
      m_writing.pending = true;
    }
    return size;
  }

  bool writeAll(const SceneLink::Bytes* parts, size_t count) override
  {
    return writeAllTo(m_pipe, m_writing, parts, count);
  }

  void awaitReadable(std::chrono::microseconds patience) override
  {
    if (!m_reading.pending)
    {
      // An empty read ends once there are bytes, or no other end.
      if (ReadFile(m_pipe, nullptr, 0, nullptr, &m_reading) ||
          GetLastError() != ERROR_IO_PENDING)
      {
        return;
      }
      m_reading.pending = true;
    }
    // A wait's own timeout is as coarse as the system's tick, which is
    // longer than a host's frame.
    LARGE_INTEGER due;
    due.QuadPart = -10 * patience.count();
    HANDLE either[] = {m_reading.hEvent, m_timer};
    if (m_timer != nullptr &&
        SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE))
    {
      WaitForMultipleObjects(2, either, FALSE, INFINITE);
    }
    else
    {
      WaitForSingleObject(
          m_reading.hEvent,
          // Up: 0 would not wait.
          static_cast<DWORD>((patience.count() + 999) / 1000));
    }
  }

protected:
  HANDLE m_pipe;

private:
  // Null on a system without one finer than its tick.
  HANDLE m_timer;
  Operation m_reading;
  Operation m_writing;
  std::vector<uint8_t> m_held;
};

class ProcessChild : public OverPipe<SceneChild>
{
public:
  ProcessChild(
      HANDLE process,
      HANDLE pipe,
      std::vector<uint8_t> head,
      std::vector<uint8_t>&& file)
      : OverPipe(pipe)
      , m_process(process)
      // Megabytes the host's thread must not wait on the pipe to take.
      , m_loader([pipe,
                  process,
                  sent = &m_sent,
                  head = std::move(head),
                  file = std::move(file)] {
        Operation writing;
        Bytes parts[] = {
            {head.data(), head.size()},
            {file.data(), file.size()},
        };
        // Until the child is gone, not the pipe: a process another thread
        // starts meanwhile may take the child's end with it.
        writeAllTo(pipe, writing, parts, 2, process);
        sent->store(true);
      })
  {}

  ~ProcessChild() override
  {
    TerminateProcess(m_process, 1);
    WaitForSingleObject(m_process, INFINITE);
    // The loader's write ends once the child is gone, and only then may the
    // pipe go.
    m_loader.join();
    CloseHandle(m_process);
  }

  bool started() const override { return m_sent.load(); }
  int id() const override { return static_cast<int>(GetProcessId(m_process)); }

private:
  HANDLE m_process;
  std::atomic<bool> m_sent{false};
  std::thread m_loader;
};

// The host's environment and where the child finds its end of the pipe.
std::wstring childEnvironment(HANDLE pipe)
{
  wchar_t* own = GetEnvironmentStringsW();
  const wchar_t* end = own;
  while (*end != 0)
  {
    end += wcslen(end) + 1;
  }
  std::wstring environment(static_cast<const wchar_t*>(own), end);
  FreeEnvironmentStringsW(own);
  environment += kPipeVariable;
  environment += L'=';
  environment += std::to_wstring(reinterpret_cast<uintptr_t>(pipe));
  environment.append(2, L'\0');
  return environment;
}
} // namespace

void takeInteractivePriority() {}

void ProcessScene::setChildArguments(std::vector<std::string> arguments)
{
  childArguments() = std::move(arguments);
}

std::unique_ptr<SceneChild> SceneChild::start(
    std::vector<uint8_t> head,
    std::vector<uint8_t>& file,
    const std::vector<std::string>& ownArguments)
{
  std::wstring path(32768, 0);
  path.resize(GetModuleFileNameW(
      nullptr,
      path.data(),
      static_cast<DWORD>(path.size())));
  HANDLE job = hostJob();
  if (path.empty() || job == nullptr)
  {
    return nullptr;
  }
  std::wstring line;
  appendArgument(line, path);
  for (const std::string& argument :
       ownArguments.empty() ? childArguments() : ownArguments)
  {
    appendArgument(line, wide(argument));
  }

  // Named so the host's end can be read with a wait that times out, which
  // an anonymous pipe's cannot.
  static std::atomic<uint32_t> made{0};
  std::wstring name = L"\\\\.\\pipe\\rive-scene-" +
                      std::to_wstring(GetCurrentProcessId()) + L"-" +
                      std::to_wstring(made++);
  HANDLE ours = CreateNamedPipeW(
      name.c_str(),
      PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
      1,
      kPipeBytes,
      kPipeBytes,
      0,
      nullptr);
  if (ours == INVALID_HANDLE_VALUE)
  {
    return nullptr;
  }
  SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE theirs = CreateFileW(
      name.c_str(),
      GENERIC_READ | GENERIC_WRITE,
      0,
      &inheritable,
      OPEN_EXISTING,
      FILE_FLAG_OVERLAPPED,
      nullptr);
  if (theirs == INVALID_HANDLE_VALUE)
  {
    CloseHandle(ours);
    return nullptr;
  }

  // The child takes its end of the pipe and the standard three, nothing
  // else.
  std::vector<HANDLE> inherited{theirs};
  for (DWORD which : {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE})
  {
    HANDLE standard = GetStdHandle(which);
    DWORD flags;
    if (standard != nullptr && standard != INVALID_HANDLE_VALUE &&
        GetHandleInformation(standard, &flags) &&
        (flags & HANDLE_FLAG_INHERIT) != 0 &&
        std::find(inherited.begin(), inherited.end(), standard) ==
            inherited.end())
    {
      inherited.push_back(standard);
    }
  }
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
  std::vector<uint8_t> attributes(size);
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(
      attributes.data());
  std::wstring environment = childEnvironment(theirs);
  PROCESS_INFORMATION child{};
  bool started = false;
  if (InitializeProcThreadAttributeList(startup.lpAttributeList, 2, 0, &size))
  {
    started = UpdateProcThreadAttribute(
                  startup.lpAttributeList,
                  0,
                  PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                  inherited.data(),
                  inherited.size() * sizeof(HANDLE),
                  nullptr,
                  nullptr) &&
              // In the job from its first instruction, so there is no
              // moment it would outlive its host.
              UpdateProcThreadAttribute(
                  startup.lpAttributeList,
                  0,
                  PROC_THREAD_ATTRIBUTE_JOB_LIST,
                  &job,
                  sizeof(job),
                  nullptr,
                  nullptr) &&
              CreateProcessW(
                  path.c_str(),
                  line.data(),
                  nullptr,
                  nullptr,
                  TRUE,
                  EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                  environment.data(),
                  nullptr,
                  &startup.StartupInfo,
                  &child);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
  }
  CloseHandle(theirs);
  if (!started)
  {
    CloseHandle(ours);
    return nullptr;
  }
  CloseHandle(child.hThread);
  return std::make_unique<ProcessChild>(
      child.hProcess,
      ours,
      std::move(head),
      std::move(file));
}

int runSceneChild(int, const ArtboardLaneOptions& options)
{
  wchar_t text[32];
  DWORD length = GetEnvironmentVariableW(kPipeVariable, text, 32);
  if (length == 0 || length >= 32)
  {
    return 1;
  }
  // Neither is for a child of this one.
  SetEnvironmentVariableW(kPipeVariable, nullptr);
  HANDLE pipe = reinterpret_cast<HANDLE>(
      static_cast<uintptr_t>(_wcstoui64(text, nullptr, 10)));
  SetHandleInformation(pipe, HANDLE_FLAG_INHERIT, 0);
  if (const char* priority = getenv("RIVE_SCENE_PRIORITY");
      priority == nullptr || priority[0] != '0')
  {
    takeInteractivePriority();
  }
  OverPipe<SceneLink> host(pipe);
  return runSceneChild(host, options);
}

int runSceneChild(int socket)
{
  return runSceneChild(socket, ArtboardLaneOptions());
}
} // namespace rive::cmd
#endif
