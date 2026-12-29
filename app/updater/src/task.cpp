// The logon task "\PushMPC\Apply pending update" (Task Scheduler 2.0, per user, least privilege).
#include "updater.h"
#include <taskschd.h>
#include <comdef.h>
#include <lmcons.h>
#define SECURITY_WIN32
#include <security.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "secur32.lib")

namespace pm::updater {

namespace {
std::wstring UserName() {
    wchar_t buf[512]; ULONG n = 512;
    if (GetUserNameExW(NameSamCompatible, buf, &n)) return buf;
    DWORD m = 512; GetUserNameW(buf, &m); return buf;
}
std::wstring XmlEsc(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) { if (c == L'&') o += L"&amp;"; else if (c == L'<') o += L"&lt;"; else if (c == L'>') o += L"&gt;"; else if (c == L'"') o += L"&quot;"; else o += c; }
    return o;
}
}
int RegisterTask(bool remove) {
    if (!update::OwnsTask(pm::Root())) { Log::Write(L"a redirected run: the logon task is left as it is"); return 0; }
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool coInit = SUCCEEDED(hr);
    ITaskService* svc = nullptr;
    int rc = 1;
    hr = CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_ITaskService, reinterpret_cast<void**>(&svc));
    if (SUCCEEDED(hr)) hr = svc->Connect(_variant_t(), _variant_t(), _variant_t(), _variant_t());
    if (SUCCEEDED(hr)) {
        ITaskFolder* root = nullptr; ITaskFolder* folder = nullptr;
        svc->GetFolder(_bstr_t(L"\\"), &root);
        if (root) {
            if (FAILED(root->GetFolder(_bstr_t(kTaskFolder), &folder)) && !remove) root->CreateFolder(_bstr_t(kTaskFolder), _variant_t(), &folder);
        }
        if (remove) {
            if (folder) {
                hr = folder->DeleteTask(_bstr_t(kTaskName), 0);
                Log::Writef(L"task removed (0x%08lx)", hr);
                IRegisteredTaskCollection* tasks = nullptr; LONG count = 1;
                if (SUCCEEDED(folder->GetTasks(TASK_ENUM_HIDDEN, &tasks)) && tasks) { tasks->get_Count(&count); tasks->Release(); }
                folder->Release(); folder = nullptr;
                if (count == 0 && root) root->DeleteFolder(_bstr_t(kTaskFolder), 0);
            }
            rc = 0;
        } else if (folder) {
            std::wstring user = XmlEsc(UserName());
            std::wstring exe = XmlEsc(JoinPath(InstallDir(), kUpdaterExe));
            std::wstring xml =
                L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
                L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
                L" <RegistrationInfo><Description>Installs a downloaded " + PN + L" update at logon, when MPC-HC or MPC-BE is not running. Registered only while " + PN + L"'s automatic updates are on.</Description><URI>" + XmlEsc(std::wstring(kTaskFolder) + L"\\" + kTaskName) + L"</URI></RegistrationInfo>\r\n"
                L" <Triggers><LogonTrigger><Enabled>true</Enabled><UserId>" + user + L"</UserId><Delay>PT1M</Delay></LogonTrigger></Triggers>\r\n"
                L" <Principals><Principal id=\"Author\"><UserId>" + user + L"</UserId><LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>\r\n"
                L" <Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
                L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><AllowHardTerminate>true</AllowHardTerminate><StartWhenAvailable>true</StartWhenAvailable>"
                L"<RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable><IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>"
                L"<AllowStartOnDemand>true</AllowStartOnDemand><Enabled>true</Enabled><Hidden>false</Hidden><RunOnlyIfIdle>false</RunOnlyIfIdle>"
                L"<ExecutionTimeLimit>PT30M</ExecutionTimeLimit><Priority>7</Priority></Settings>\r\n"
                L" <Actions Context=\"Author\"><Exec><Command>\"" + exe + L"\"</Command><Arguments>--apply --from-task</Arguments></Exec></Actions>\r\n"
                L"</Task>\r\n";
            IRegisteredTask* task = nullptr;
            hr = folder->RegisterTask(_bstr_t(kTaskName), _bstr_t(xml.c_str()), TASK_CREATE_OR_UPDATE, _variant_t(), _variant_t(),
                                      TASK_LOGON_INTERACTIVE_TOKEN, _variant_t(L""), &task);
            Log::Writef(L"task %s\\%s registered (0x%08lx)", kTaskFolder, kTaskName, hr);
            if (task) task->Release();
            rc = SUCCEEDED(hr) ? 0 : 1;
            if (FAILED(hr)) Say(Format(L"The logon task could not be registered (0x%08lx): pending updates then install when the filter next checks.", hr));
        }
        if (folder) folder->Release();
        if (root) root->Release();
    } else Log::Writef(L"Task Scheduler not available (0x%08lx)", hr);
    if (svc) svc->Release();
    if (coInit) CoUninitialize();
    return rc;
}
}  // namespace pm::updater
