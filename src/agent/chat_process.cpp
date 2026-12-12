#include "chat_process.h"

#include <shlobj.h>
#include <wincrypt.h>

#include <array>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace zzz {
namespace fs = std::filesystem;

namespace {
struct Pipe {
    Handle reader, writer;
    explicit Pipe(bool readHere)
    {
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
        HANDLE input = nullptr, output = nullptr;
        if (!CreatePipe(&input, &output, &attributes, 0))
            throw std::runtime_error("Could not open the agent service pipe");
        reader.reset(input);
        writer.reset(output);
        if (!SetHandleInformation(readHere ? input : output, HANDLE_FLAG_INHERIT, 0))
            throw std::runtime_error("Could not set agent pipe inheritance");
    }
};

fs::path configuredPython(const ProfilePaths& profile, const char* relativePath)
{
    const auto path = profile.find(relativePath);
    if (path.empty()) return {};
    try {
        std::ifstream input(path);
        const auto config = Json::parse(input, nullptr, false);
        if (!config.is_object()) return {};
        const auto configured = config.value("pythonExecutable", std::string{});
        if (!configured.empty()) {
            const auto candidate = fs::path(wide(configured));
            if (fs::is_regular_file(candidate)) return candidate;
        }
    } catch (...) {}
    return {};
}

fs::path namedCondaPython(std::wstring_view envName)
{
    PWSTR home = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DEFAULT, nullptr, &home))) return {};
    const fs::path envList = fs::path(home) / ".conda" / "environments.txt";
    CoTaskMemFree(home);
    std::ifstream input(envList);
    if (!input) return {};
    std::string line;
    while (std::getline(input, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        if (line.empty()) continue;
        const fs::path envDir(wide(line));
        if (envDir.filename().native() == envName) {
            const auto exe = envDir / "python.exe";
            if (fs::is_regular_file(exe)) return exe;
        }
    }
    return {};
}

fs::path voicePython(const ProfilePaths& profile)
{
    if (auto configured = configuredPython(profile, "chat/config.json"); !configured.empty()) return configured;
    if (auto legacyTts = configuredPython(profile, "chat/tts.json"); !legacyTts.empty()) return legacyTts;
    if (auto conda = namedCondaPython(L"zzz-ellen-desktopPet"); !conda.empty()) return conda;
    std::wstring result(32768, L'\0');
    const auto n = SearchPathW(nullptr, L"python.exe", nullptr, DWORD(result.size()), result.data(), nullptr);
    if (!n || n >= result.size()) throw std::runtime_error("Python was not found. Configure chat/config.json.");
    result.resize(n);
    return fs::path(result);
}
} // namespace

std::wstring wide(std::string_view text)
{
    if (text.empty()) return {};
    const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), nullptr, 0);
    if (!count) throw std::runtime_error("Invalid UTF-8 from the agent service");
    std::wstring output(count, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()), output.data(), count);
    return output;
}

std::string utf8(std::wstring_view text)
{
    if (text.empty()) return {};
    const auto count = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string output(count, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), output.data(), count, nullptr, nullptr);
    return output;
}

std::wstring commandArgument(std::wstring_view value)
{
    std::wstring result{L"\""};
    std::size_t slashes = 0;
    for (auto ch : value) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        result.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        result.push_back(ch);
        slashes = 0;
    }
    return result.append(slashes * 2, L'\\') + L'\"';
}

std::vector<std::uint8_t> audioBytes(const std::string& encoded)
{
    DWORD size = 0;
    if (!CryptStringToBinaryA(encoded.data(), DWORD(encoded.size()), CRYPT_STRING_BASE64, nullptr, &size, nullptr, nullptr))
        throw std::runtime_error("The speech service returned invalid audio");
    std::vector<std::uint8_t> bytes(size);
    if (!CryptStringToBinaryA(encoded.data(), DWORD(encoded.size()), CRYPT_STRING_BASE64,
            bytes.data(), &size, nullptr, nullptr))
        throw std::runtime_error("Could not decode speech audio");
    return bytes;
}

Json readVoiceSettings(const ProfilePaths& profile)
{
    const auto path = profile.find("chat/stt.json");
    if (path.empty()) return Json::object();
    std::ifstream input(path);
    const auto parsed = Json::parse(input, nullptr, false);
    return parsed.is_object() ? parsed : Json::object();
}

fs::path temporaryRecording()
{
    std::array<wchar_t, MAX_PATH> file{};
    if (!GetTempFileNameW(fs::temp_directory_path().c_str(), L"zzm", 0, file.data()))
        throw std::runtime_error("无法创建临时录音。");
    return fs::path(file.data());
}

ChatProcess::~ChatProcess()
{
    stop();
}

void ChatProcess::startAgent(const ProfilePaths& profile, const fs::path& assets, const fs::path& runtimeJson)
{
    std::wstring extra = L" --worker host --assets " + commandArgument(fs::absolute(assets).native());
    if (!runtimeJson.empty()) extra += L" --runtime " + commandArgument(fs::absolute(runtimeJson).native());
    launch(profile, std::move(extra), false);
}

void ChatProcess::startAgentWorker(const ProfilePaths& profile, std::wstring_view workerKind)
{
    launch(profile, L" --worker " + std::wstring(workerKind), true);
}

void ChatProcess::launch(const ProfilePaths& profile, std::wstring extraArguments, bool voiceWorker)
{
    stop();
    const auto appDir = executablePath().parent_path();
    const auto python = voiceWorker ? voicePython(profile) : appDir / L"agent-python" / L"python.exe";
    if (!voiceWorker && !fs::is_regular_file(python))
        throw std::runtime_error("Missing bundled Agent runtime (agent-python/python.exe). Extract the full Windows package.");
    const auto script = appDir / L"agent_bridge.py";
    if (!fs::is_regular_file(script))
        throw std::runtime_error("Missing " + script.filename().string() + " alongside the executable");
    if (profile.native.empty())
        throw std::runtime_error("Missing profile directory for agent service");
    fs::create_directories(profile.native);
    std::wstring arguments = commandArgument(python.native()) + L" -u " + commandArgument(script.native()) +
        L" --native " + commandArgument(fs::absolute(profile.native).native()) + extraArguments;

    Pipe stdinPipe(false), stdoutPipe(true);
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        throw std::runtime_error("Could not create the agent worker job");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = stdinPipe.reader.get();
    startup.hStdOutput = startup.hStdError = stdoutPipe.writer.get();
    PROCESS_INFORMATION created{};
    if (!CreateProcessW(python.c_str(), arguments.data(), nullptr, nullptr, TRUE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, profile.native.c_str(), &startup, &created))
        throw std::runtime_error("Could not launch the agent service");
    Handle process(created.hProcess), thread(created.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
        TerminateProcess(process.get(), 1);
        throw std::runtime_error("Could not start the agent worker job");
    }
    process_ = std::move(process);
    job_ = std::move(job);
    input_ = std::move(stdinPipe.writer);
    reader_ = std::thread([this, pipe = std::move(stdoutPipe.reader)] { read(pipe.get()); });
}

void ChatProcess::stop()
{
    input_.reset();
    if (process_) WaitForSingleObject(process_.get(), 250);
    job_.reset();
    if (reader_.joinable()) reader_.join();
    process_.reset();
    std::lock_guard lock(mutex_);
    messages_.clear();
}

void ChatProcess::write(const Json& message)
{
    auto line = message.dump(-1, ' ', false, Json::error_handler_t::replace) + '\n';
    DWORD bytes = 0;
    if (!input_ || !WriteFile(input_.get(), line.data(), DWORD(line.size()), &bytes, nullptr) || bytes != line.size())
        throw std::runtime_error("The agent service is not responding");
}

std::deque<Json> ChatProcess::drain()
{
    std::lock_guard lock(mutex_);
    return std::exchange(messages_, {});
}

void ChatProcess::read(HANDLE pipe)
{
    std::array<char, 16384> buffer;
    std::string pending, error;
    DWORD size = 0;
    while (ReadFile(pipe, buffer.data(), DWORD(buffer.size()), &size, nullptr) && size) {
        pending.append(buffer.data(), size);
        std::size_t consumed = 0;
        for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n', consumed)) {
            const std::string_view line(pending.data() + consumed, end - consumed);
            auto message = Json::parse(line, nullptr, false);
            if (message.is_object()) {
                std::lock_guard lock(mutex_);
                messages_.push_back(std::move(message));
            } else if (!line.empty()) error.assign(line.substr(0, 1000));
            consumed = end + 1;
        }
        pending.erase(0, consumed);
    }
    std::lock_guard lock(mutex_);
    messages_.push_back({{"kind", "closed"}, {"message", error}});
}

} // namespace zzz
