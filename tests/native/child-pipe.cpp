#define NOMINMAX
#include "Common/BatchIpc.h"
#include <cstdlib>
#include <iostream>
using namespace BatchIpc;
void require(bool ok, const char* what) {
  if (!ok) { std::cerr << "FAIL " << what << " / " << GetLastError() << "\n"; std::exit(1); }
}
int wmain() {
  wchar_t buffer[32768]{};
  require(GetCurrentDirectoryW(_countof(buffer), buffer)>0,"cwd");
  const std::wstring folder(buffer);
  const std::wstring name = PipePrefix + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
  const auto qn = QuiescedEventName(name);
  const auto q = CreateEventW(nullptr, TRUE, TRUE, qn.c_str());
  require(q!=nullptr,"quiesced event");
  const auto pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED,
      PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, nullptr);
  require(pipe!=INVALID_HANDLE_VALUE,"create pipe");
  OVERLAPPED connect{};
  connect.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  const auto connected = ConnectNamedPipe(pipe, &connect);
  require(!connected && GetLastError()==ERROR_IO_PENDING,"pending connect");
  require(SetEnvironmentVariableW(PipeEnvironment,name.c_str()),"set env");
  require(LoadLibraryW((folder+L"\\CxdecExtractorUI.dll").c_str())!=nullptr,"load child UI");
  require(WaitForSingleObject(connect.hEvent,3000)==WAIT_OBJECT_0,"child connect");
  unsigned int childSeq = 0, hostSeq = 0;
  auto read = [&]() {
    Frame frame;
    require(ReadFrame(pipe, frame, nullptr, 3000)==IoResult::Ok,"read frame");
    require(frame.seq==++childSeq,"child sequence");
    return frame;
  };
  require(read().kind==Kind::Hello,"hello");
  require(read().kind==Kind::Ready,"ready");
  auto file = [&](const wchar_t* filename) {
    auto path = folder + L"\\" + filename;
    auto h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    require(h!=INVALID_HANDLE_VALUE,"create fixture"); CloseHandle(h);
    return path;
  };
  const auto stop = file(L"stop.xp3"), good = file(L"星夜.xp3"), bad = file(L"bad.xp3");
  auto begin = [&](unsigned int id, std::initializer_list<std::wstring> files, Kind want=Kind::Started) {
    Frame frame{Kind::Start,id,++hostSeq};
    require(PutString(frame.payload, folder+L"\\输出"),"put output");
    PutU32(frame.payload,static_cast<unsigned int>(files.size()));
    for (const auto& path : files) require(PutString(frame.payload,path),"put input path");
    require(WriteFrame(pipe,frame,nullptr,3000)==IoResult::Ok,"write start");
    const auto got = read();
    require(got.kind==want && got.batchId==id,"start reply");
    if(want==Kind::Started) require(WaitForSingleObject(q,0)==WAIT_TIMEOUT || files.size()!=2,"active write lock");
  };
  auto progress = [&](const Frame& f, TaskState want, unsigned int wantId, const wchar_t* wantDetail=nullptr) {
    require(f.kind==Kind::TaskUpdate,"task type");
    Reader r{f.payload};
    std::uint32_t id, state, current, total;
    std::wstring detail;
    require(r.U32(id)&&r.U32(state)&&r.U32(current)&&r.U32(total)&&r.String(detail)&&r.End(),"task fields");
    require(id==wantId && state==static_cast<unsigned int>(want),"task state");
    if (wantDetail) require(detail==wantDetail,"Unicode detailed result");
  };
  auto finish = [&](unsigned int id, Outcome outcome) {
    const auto f = read();
    std::uint32_t actual;
    Reader r{f.payload};
    require(f.kind==Kind::Finished && f.batchId==id && r.U32(actual) && r.End() &&
      actual==static_cast<unsigned int>(outcome),"finish");
    require(WaitForSingleObject(q,0)==WAIT_OBJECT_0,"quiescence");
  };
  begin(1,{stop,good});
  progress(read(),TaskState::Running,1);
  require(WriteFrame(pipe,{Kind::Stop,1,++hostSeq},nullptr,3000)==IoResult::Ok,"request stop");
  auto a = read(), b=read();
  if(a.payload[0]==2) std::swap(a,b);
  progress(a,TaskState::Cancelled,1,L"已取消");
  progress(b,TaskState::Cancelled,2,L"已取消，未开始解包");
  finish(1,Outcome::Cancelled);
  begin(2,{good,good},Kind::Error);
  require(WaitForSingleObject(q,0)==WAIT_OBJECT_0,"rejected start restored quiescence");
  begin(3,{good});
  progress(read(),TaskState::Done,1,L"成功:星夜");
  finish(3,Outcome::Success);
  begin(4,{bad});
  progress(read(),TaskState::Failed,1,L"错误:封包");
  finish(4,Outcome::Failed);
  begin(5,{stop});
  progress(read(),TaskState::Running,1);
  require(DisconnectNamedPipe(pipe),"disconnect running session");
  require(WaitForSingleObject(q,20)==WAIT_TIMEOUT,"disconnect did not unlock running worker");
  require(WaitForSingleObject(q,3000)==WAIT_OBJECT_0,"disconnect stopped and unlocked worker");
  std::cout << "PASS: managed handshake, stop clears queued tasks, rejected start, reuse, Unicode details, disconnect quiescence\n";
}
