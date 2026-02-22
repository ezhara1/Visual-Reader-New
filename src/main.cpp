#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <richedit.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <urlmon.h>
#include <winhttp.h>
#include <gdiplus.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <functional>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Gdiplus.lib")
#pragma comment(lib, "Msimg32.lib")
#pragma comment(lib, "Shlwapi.lib")
#pragma comment(lib, "Urlmon.lib")
#pragma comment(lib, "Winhttp.lib")
#pragma comment(lib, "Winmm.lib")

namespace {

constexpr wchar_t kWindowClass[] = L"VisualReaderMainWindow";
constexpr wchar_t kAppTitle[] = L"Visual Reader AI";

constexpr int IDC_BTN_OPEN = 1001;
constexpr int IDC_TEXT_READER = 1002;
constexpr int IDC_EDIT_INSIGHTS = 1003;
constexpr int IDC_BTN_SUMMARIZE = 1004;
constexpr int IDC_BTN_VISUALIZE = 1005;
constexpr int IDC_BTN_READ = 1006;
constexpr int IDC_COMBO_VOICE = 1007;
constexpr int IDC_IMAGE_PANEL = 1008;
constexpr int IDC_STATUS = 1009;

constexpr int IDM_CTX_DEFINE = 2001;
constexpr int IDM_CTX_SUMMARIZE = 2002;
constexpr int IDM_CTX_VISUALIZE = 2003;
constexpr int IDM_CTX_READ = 2004;

constexpr UINT WM_APP_ASYNC_RESULT = WM_APP + 17;

struct AsyncResult {
    enum class Type {
        Definition,
        Summary,
        Image,
        Speech,
        Error
    } type;

    std::wstring text;
    std::wstring auxiliary;
};

struct HttpResponse {
    bool ok = false;
    DWORD status = 0;
    std::string body;
    std::string error;
};

struct AppState {
    HWND hwnd = nullptr;
    HWND btnOpen = nullptr;
    HWND textReader = nullptr;
    HWND editInsights = nullptr;
    HWND btnSummarize = nullptr;
    HWND btnVisualize = nullptr;
    HWND btnRead = nullptr;
    HWND comboVoice = nullptr;
    HWND imagePanel = nullptr;
    HWND status = nullptr;

    HFONT fontUi = nullptr;
    HFONT fontReader = nullptr;

    std::wstring loadedText;
    std::wstring lastWord;
    std::wstring imagePath;

    std::mutex queueMutex;
    std::vector<AsyncResult> asyncQueue;
    std::atomic<bool> busy{false};

    ULONG_PTR gdiplusToken = 0;
    std::unique_ptr<Gdiplus::Bitmap> imageBitmap;
};

AppState g_state;

std::wstring Utf8ToWide(const std::string& input) {
    if (input.empty()) return L"";
    int needed = MultiByteToWideChar(CP_UTF8, 0, input.data(), static_cast<int>(input.size()), nullptr, 0);
    if (needed <= 0) return L"";
    std::wstring out(needed, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, input.data(), static_cast<int>(input.size()), out.data(), needed);
    return out;
}

std::string WideToUtf8(const std::wstring& input) {
    if (input.empty()) return "";
    int needed = WideCharToMultiByte(CP_UTF8, 0, input.data(), static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return "";
    std::string out(needed, '\0');
    WideCharToMultiByte(CP_UTF8, 0, input.data(), static_cast<int>(input.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring GetEnvWide(const wchar_t* key, const wchar_t* fallback = L"") {
    DWORD size = GetEnvironmentVariableW(key, nullptr, 0);
    if (size == 0) return fallback;
    std::wstring value(size, L'\0');
    GetEnvironmentVariableW(key, value.data(), size);
    if (!value.empty() && value.back() == L'\0') value.pop_back();
    return value;
}

std::string JsonEscape(const std::string& input) {
    std::string out;
    out.reserve(input.size() + input.size() / 3);
    for (char c : input) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    out += " ";
                } else {
                    out += c;
                }
        }
    }
    return out;
}

std::string JsonUnescape(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        char c = input[i];
        if (c == '\\' && i + 1 < input.size()) {
            char n = input[++i];
            switch (n) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u':
                    if (i + 4 < input.size()) {
                        std::string hex = input.substr(i + 1, 4);
                        wchar_t wc = static_cast<wchar_t>(strtol(hex.c_str(), nullptr, 16));
                        out += WideToUtf8(std::wstring(1, wc));
                        i += 4;
                    }
                    break;
                default:
                    out.push_back(n);
            }
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string ExtractJsonStringField(const std::string& json, const std::string& fieldName, size_t startPos = 0) {
    const std::string key = "\"" + fieldName + "\"";
    size_t keyPos = json.find(key, startPos);
    if (keyPos == std::string::npos) return "";
    size_t colon = json.find(':', keyPos + key.size());
    if (colon == std::string::npos) return "";
    size_t quote = json.find('"', colon + 1);
    if (quote == std::string::npos) return "";

    std::string result;
    bool escaped = false;
    for (size_t i = quote + 1; i < json.size(); ++i) {
        char c = json[i];
        if (escaped) {
            result.push_back(c);
            escaped = false;
            continue;
        }
        if (c == '\\') {
            result.push_back(c);
            escaped = true;
            continue;
        }
        if (c == '"') {
            return JsonUnescape(result);
        }
        result.push_back(c);
    }
    return "";
}

HttpResponse HttpPostJson(const std::wstring& endpointUrl, const std::string& payload, const std::wstring& apiKey) {
    HttpResponse response;

    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = _countof(host);
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = _countof(path);

    if (!WinHttpCrackUrl(endpointUrl.c_str(), 0, 0, &parts)) {
        response.error = "Failed to parse endpoint URL";
        return response;
    }

    std::wstring hostName(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring pathName(parts.lpszUrlPath, parts.dwUrlPathLength);

    HINTERNET session = WinHttpOpen(L"VisualReaderAI/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        response.error = "WinHttpOpen failed";
        return response;
    }

    HINTERNET connect = WinHttpConnect(session, hostName.c_str(), parts.nPort, 0);
    if (!connect) {
        WinHttpCloseHandle(session);
        response.error = "WinHttpConnect failed";
        return response;
    }

    const bool isHttps = parts.nScheme == INTERNET_SCHEME_HTTPS;
    HINTERNET request = WinHttpOpenRequest(connect, L"POST", pathName.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           isHttps ? WINHTTP_FLAG_SECURE : 0);
    if (!request) {
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        response.error = "WinHttpOpenRequest failed";
        return response;
    }

    std::wstring headers = L"Content-Type: application/json\r\nAuthorization: Bearer " + apiKey + L"\r\n";
    BOOL sent = WinHttpSendRequest(request,
                                   headers.c_str(),
                                   static_cast<DWORD>(headers.size()),
                                   (LPVOID)payload.data(),
                                   static_cast<DWORD>(payload.size()),
                                   static_cast<DWORD>(payload.size()),
                                   0);
    if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
        response.error = "HTTP request failed";
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return response;
    }

    DWORD statusSize = sizeof(response.status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &response.status, &statusSize, WINHTTP_NO_HEADER_INDEX);

    std::string body;
    DWORD bytesAvailable = 0;
    do {
        if (!WinHttpQueryDataAvailable(request, &bytesAvailable)) {
            break;
        }
        if (bytesAvailable == 0) {
            break;
        }
        std::string chunk(bytesAvailable, '\0');
        DWORD bytesRead = 0;
        if (!WinHttpReadData(request, chunk.data(), bytesAvailable, &bytesRead)) {
            break;
        }
        chunk.resize(bytesRead);
        body += chunk;
    } while (bytesAvailable > 0);

    response.body = std::move(body);
    response.ok = response.status >= 200 && response.status < 300;

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return response;
}

HttpResponse HttpPostBinary(const std::wstring& endpointUrl, const std::string& payload, const std::wstring& apiKey) {
    return HttpPostJson(endpointUrl, payload, apiKey);
}

bool DownloadUrlToPath(const std::wstring& url, const std::wstring& path) {
    HRESULT hr = URLDownloadToFileW(nullptr, url.c_str(), path.c_str(), 0, nullptr);
    return SUCCEEDED(hr);
}

std::wstring ReadTextFile(const std::wstring& path) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file) {
        return L"";
    }

    std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (bytes.empty()) {
        return L"";
    }

    if (bytes.size() >= 2 &&
        static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xFE) {
        std::wstring out;
        out.resize((bytes.size() - 2) / 2);
        std::memcpy(out.data(), bytes.data() + 2, out.size() * sizeof(wchar_t));
        return out;
    }

    if (bytes.size() >= 2 &&
        static_cast<unsigned char>(bytes[0]) == 0xFE &&
        static_cast<unsigned char>(bytes[1]) == 0xFF) {
        std::wstring out;
        out.reserve((bytes.size() - 2) / 2);
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) {
            wchar_t ch = static_cast<wchar_t>((static_cast<unsigned char>(bytes[i]) << 8) |
                                              static_cast<unsigned char>(bytes[i + 1]));
            out.push_back(ch);
        }
        return out;
    }

    if (bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        bytes.erase(0, 3);
    }

    return Utf8ToWide(bytes);
}

void SetStatus(const std::wstring& text) {
    SetWindowTextW(g_state.status, text.c_str());
}

void AppendInsight(const std::wstring& heading, const std::wstring& body) {
    std::wstring existing;
    int len = GetWindowTextLengthW(g_state.editInsights);
    existing.resize(len + 1);
    if (len > 0) {
        GetWindowTextW(g_state.editInsights, existing.data(), len + 1);
        existing.resize(len);
    } else {
        existing.clear();
    }

    std::wstring content = existing;
    if (!content.empty()) {
        content += L"\r\n\r\n";
    }
    content += heading + L"\r\n" + body;

    SetWindowTextW(g_state.editInsights, content.c_str());
}

std::wstring GetSelectionText() {
    CHARRANGE cr{};
    SendMessageW(g_state.textReader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&cr));
    if (cr.cpMax <= cr.cpMin) return L"";

    int total = GetWindowTextLengthW(g_state.textReader);
    if (total <= 0) return L"";

    std::wstring all(total + 1, L'\0');
    GetWindowTextW(g_state.textReader, all.data(), total + 1);
    all.resize(total);

    long start = std::clamp(cr.cpMin, 0L, static_cast<long>(all.size()));
    long end = std::clamp(cr.cpMax, 0L, static_cast<long>(all.size()));
    if (end <= start) return L"";
    return all.substr(start, end - start);
}

bool IsWordChar(wchar_t c) {
    return iswalnum(c) || c == L'\'' || c == L'-';
}

std::wstring GetWordAtCharIndex(long index) {
    int total = GetWindowTextLengthW(g_state.textReader);
    if (total <= 0) return L"";

    std::wstring all(total + 1, L'\0');
    GetWindowTextW(g_state.textReader, all.data(), total + 1);
    all.resize(total);
    if (index < 0 || index >= static_cast<long>(all.size())) return L"";

    if (!IsWordChar(all[index])) {
        if (index > 0 && IsWordChar(all[index - 1])) {
            index -= 1;
        } else {
            return L"";
        }
    }

    long start = index;
    while (start > 0 && IsWordChar(all[start - 1])) --start;

    long end = index;
    while (end + 1 < static_cast<long>(all.size()) && IsWordChar(all[end + 1])) ++end;

    return all.substr(start, end - start + 1);
}

std::wstring GetChosenVoice() {
    wchar_t voice[64]{};
    int sel = static_cast<int>(SendMessageW(g_state.comboVoice, CB_GETCURSEL, 0, 0));
    if (sel < 0) sel = 0;
    SendMessageW(g_state.comboVoice, CB_GETLBTEXT, sel, reinterpret_cast<LPARAM>(voice));
    return voice;
}

void EnqueueAsyncResult(AsyncResult result) {
    std::lock_guard<std::mutex> lock(g_state.queueMutex);
    g_state.asyncQueue.push_back(std::move(result));
}

void PostAsync(AsyncResult result) {
    EnqueueAsyncResult(std::move(result));
    PostMessageW(g_state.hwnd, WM_APP_ASYNC_RESULT, 0, 0);
}

std::wstring BuildOpenAiBase() {
    std::wstring base = GetEnvWide(L"OPENAI_BASE_URL", L"https://api.openai.com");
    while (!base.empty() && base.back() == L'/') {
        base.pop_back();
    }
    return base;
}

std::wstring RequireApiKey() {
    return GetEnvWide(L"OPENAI_API_KEY", L"");
}

std::wstring RequestChatCompletion(const std::wstring& systemPrompt, const std::wstring& userText) {
    std::wstring apiKey = RequireApiKey();
    if (apiKey.empty()) {
        return L"Missing OPENAI_API_KEY environment variable.";
    }

    std::wstring model = GetEnvWide(L"OPENAI_CHAT_MODEL", L"gpt-4o-mini");
    std::wstring endpoint = BuildOpenAiBase() + L"/v1/chat/completions";

    std::string payload = "{";
    payload += "\"model\":\"" + JsonEscape(WideToUtf8(model)) + "\",";
    payload += "\"messages\":[";
    payload += "{\"role\":\"system\",\"content\":\"" + JsonEscape(WideToUtf8(systemPrompt)) + "\"},";
    payload += "{\"role\":\"user\",\"content\":\"" + JsonEscape(WideToUtf8(userText)) + "\"}";
    payload += "],\"temperature\":0.2}";

    HttpResponse rsp = HttpPostJson(endpoint, payload, apiKey);
    if (!rsp.ok) {
        return L"AI request failed (" + std::to_wstring(rsp.status) + L"): " + Utf8ToWide(rsp.body);
    }

    size_t choicesPos = rsp.body.find("\"choices\"");
    std::string content = ExtractJsonStringField(rsp.body, "content", choicesPos == std::string::npos ? 0 : choicesPos);
    if (content.empty()) {
        return L"AI response parse failed.";
    }
    return Utf8ToWide(content);
}

std::wstring RequestImageUrl(const std::wstring& prompt) {
    std::wstring apiKey = RequireApiKey();
    if (apiKey.empty()) {
        return L"";
    }

    std::wstring model = GetEnvWide(L"OPENAI_IMAGE_MODEL", L"dall-e-3");
    std::wstring endpoint = BuildOpenAiBase() + L"/v1/images/generations";

    std::string payload = "{";
    payload += "\"model\":\"" + JsonEscape(WideToUtf8(model)) + "\",";
    payload += "\"prompt\":\"" + JsonEscape(WideToUtf8(prompt)) + "\",";
    payload += "\"size\":\"1024x1024\",\"response_format\":\"url\"}";

    HttpResponse rsp = HttpPostJson(endpoint, payload, apiKey);
    if (!rsp.ok) {
        return L"";
    }

    std::string url = ExtractJsonStringField(rsp.body, "url");
    if (url.empty()) {
        return L"";
    }
    return Utf8ToWide(url);
}

bool RequestSpeech(const std::wstring& text, const std::wstring& voice, std::wstring& outPath, std::wstring& error) {
    std::wstring apiKey = RequireApiKey();
    if (apiKey.empty()) {
        error = L"Missing OPENAI_API_KEY environment variable.";
        return false;
    }

    std::wstring model = GetEnvWide(L"OPENAI_TTS_MODEL", L"gpt-4o-mini-tts");
    std::wstring endpoint = BuildOpenAiBase() + L"/v1/audio/speech";

    std::string payload = "{";
    payload += "\"model\":\"" + JsonEscape(WideToUtf8(model)) + "\",";
    payload += "\"voice\":\"" + JsonEscape(WideToUtf8(voice)) + "\",";
    payload += "\"input\":\"" + JsonEscape(WideToUtf8(text)) + "\",";
    payload += "\"format\":\"mp3\"}";

    HttpResponse rsp = HttpPostBinary(endpoint, payload, apiKey);
    if (!rsp.ok) {
        error = L"TTS request failed (" + std::to_wstring(rsp.status) + L"): " + Utf8ToWide(rsp.body);
        return false;
    }

    wchar_t tempPath[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempPath);
    outPath = std::wstring(tempPath) + L"visual_reader_tts.mp3";

    std::ofstream out(outPath, std::ios::binary);
    if (!out) {
        error = L"Could not write temporary audio file.";
        return false;
    }
    out.write(rsp.body.data(), static_cast<std::streamsize>(rsp.body.size()));
    out.close();

    return true;
}

void StartBackgroundJob(std::function<AsyncResult()> work) {
    if (g_state.busy.exchange(true)) {
        SetStatus(L"Busy: wait for current AI task to finish...");
        return;
    }

    std::thread([job = std::move(work)]() mutable {
        AsyncResult result = job();
        g_state.busy.store(false);
        PostAsync(std::move(result));
    }).detach();
}

void DoDefineWord(const std::wstring& word) {
    if (word.empty()) {
        SetStatus(L"Right-click a word first.");
        return;
    }

    SetStatus(L"Looking up definition...");
    StartBackgroundJob([word]() {
        AsyncResult r;
        r.type = AsyncResult::Type::Definition;
        r.auxiliary = word;
        std::wstring prompt = L"Explain this word as if teaching a curious reader. Include short definition, part of speech, and one example sentence.";
        r.text = RequestChatCompletion(prompt, word);
        return r;
    });
}

void DoSummarizeSelection() {
    std::wstring selected = GetSelectionText();
    if (selected.empty()) {
        SetStatus(L"Highlight some text first.");
        return;
    }

    SetStatus(L"Summarizing selection...");
    StartBackgroundJob([selected]() {
        AsyncResult r;
        r.type = AsyncResult::Type::Summary;
        std::wstring prompt = L"Summarize this selection. Include: 1) 2-3 sentence summary 2) 3 key ideas in bullets.";
        r.text = RequestChatCompletion(prompt, selected);
        return r;
    });
}

void DoVisualizeSelection() {
    std::wstring selected = GetSelectionText();
    if (selected.empty()) {
        SetStatus(L"Highlight some text first.");
        return;
    }

    SetStatus(L"Generating visual...");
    StartBackgroundJob([selected]() {
        AsyncResult r;
        r.type = AsyncResult::Type::Image;
        std::wstring imagePrompt = L"Create an evocative, cinematic illustration of this text: " + selected;
        std::wstring url = RequestImageUrl(imagePrompt);
        if (url.empty()) {
            r.text = L"Image generation failed. Check OPENAI_API_KEY / OPENAI_IMAGE_MODEL.";
            return r;
        }

        wchar_t tempPath[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tempPath);
        std::wstring out = std::wstring(tempPath) + L"visual_reader_image.png";
        if (!DownloadUrlToPath(url, out)) {
            r.text = L"Could not download generated image.";
            return r;
        }

        r.text = L"Visual generated.";
        r.auxiliary = out;
        return r;
    });
}

void DoReadSelection() {
    std::wstring selected = GetSelectionText();
    if (selected.empty()) {
        SetStatus(L"Highlight some text first.");
        return;
    }

    SetStatus(L"Generating AI speech...");
    std::wstring voice = GetChosenVoice();

    StartBackgroundJob([selected, voice]() {
        AsyncResult r;
        r.type = AsyncResult::Type::Speech;
        r.auxiliary = voice;

        std::wstring audioPath;
        std::wstring error;
        if (!RequestSpeech(selected, voice, audioPath, error)) {
            r.text = error;
            return r;
        }

        r.text = audioPath;
        return r;
    });
}

void UpdateLayout(int width, int height) {
    const int pad = 16;
    const int top = 16;
    const int headerH = 44;
    const int footerH = 26;

    const int usableW = width - pad * 3;
    const int leftW = (usableW * 62) / 100;
    const int rightW = usableW - leftW;

    const int contentTop = top + headerH + 8;
    const int contentH = height - contentTop - footerH - pad;

    MoveWindow(g_state.btnOpen, pad, top + 8, 180, 32, TRUE);

    MoveWindow(g_state.textReader,
               pad,
               contentTop,
               leftW,
               contentH,
               TRUE);

    int rightX = pad * 2 + leftW;
    int y = contentTop;

    MoveWindow(g_state.editInsights, rightX, y, rightW, 180, TRUE);
    y += 188;

    MoveWindow(g_state.imagePanel, rightX, y, rightW, 220, TRUE);
    y += 228;

    MoveWindow(g_state.comboVoice, rightX, y, rightW, 220, TRUE);
    y += 36;

    int buttonW = (rightW - 8) / 2;
    MoveWindow(g_state.btnSummarize, rightX, y, buttonW, 32, TRUE);
    MoveWindow(g_state.btnVisualize, rightX + buttonW + 8, y, buttonW, 32, TRUE);
    y += 40;

    MoveWindow(g_state.btnRead, rightX, y, rightW, 32, TRUE);

    MoveWindow(g_state.status, pad, height - footerH, width - pad * 2, 22, TRUE);
}

void SetReaderText(const std::wstring& text) {
    g_state.loadedText = text;
    SetWindowTextW(g_state.textReader, text.c_str());
}

void LoadTextFromDialog() {
    OPENFILENAMEW ofn{};
    wchar_t filePath[MAX_PATH]{};

    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_state.hwnd;
    ofn.lpstrFilter = L"Text Files (*.txt)\0*.txt\0All Files\0*.*\0";
    ofn.lpstrFile = filePath;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

    if (!GetOpenFileNameW(&ofn)) return;

    std::wstring text = ReadTextFile(filePath);
    if (text.empty()) {
        MessageBoxW(g_state.hwnd, L"Could not read that file as UTF-8 text.", L"Load Error", MB_ICONERROR);
        return;
    }

    SetReaderText(text);
    SetStatus(L"Loaded: " + std::wstring(filePath));
}

void ShowReaderContextMenu(POINT screenPt, long charIndex) {
    g_state.lastWord = GetWordAtCharIndex(charIndex);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    std::wstring label = g_state.lastWord.empty() ? L"Define word" : (L"Define \"" + g_state.lastWord + L"\"");
    AppendMenuW(menu, MF_STRING, IDM_CTX_DEFINE, label.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_CTX_SUMMARIZE, L"Summarize selection");
    AppendMenuW(menu, MF_STRING, IDM_CTX_VISUALIZE, L"Visualize selection");
    AppendMenuW(menu, MF_STRING, IDM_CTX_READ, L"Read selection aloud");

    TrackPopupMenu(menu, TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, g_state.hwnd, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK ImagePanelProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);

            HBRUSH bg = CreateSolidBrush(RGB(20, 26, 36));
            FillRect(hdc, &rc, bg);
            DeleteObject(bg);

            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(175, 198, 255));

            if (g_state.imageBitmap) {
                Gdiplus::Graphics graphics(hdc);
                graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
                UINT iw = g_state.imageBitmap->GetWidth();
                UINT ih = g_state.imageBitmap->GetHeight();
                if (iw > 0 && ih > 0) {
                    float sx = static_cast<float>(rc.right - rc.left) / static_cast<float>(iw);
                    float sy = static_cast<float>(rc.bottom - rc.top) / static_cast<float>(ih);
                    float scale = std::min(sx, sy);
                    int drawW = static_cast<int>(iw * scale);
                    int drawH = static_cast<int>(ih * scale);
                    int x = ((rc.right - rc.left) - drawW) / 2;
                    int y = ((rc.bottom - rc.top) - drawH) / 2;
                    graphics.DrawImage(g_state.imageBitmap.get(), x, y, drawW, drawH);
                }
            } else {
                DrawTextW(hdc, L"Generated visual appears here", -1, &rc,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }

            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void ApplyFontsAndStyles() {
    g_state.fontUi = CreateFontW(
        -18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_OUTLINE_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        VARIABLE_PITCH, L"Segoe UI");

    g_state.fontReader = CreateFontW(
        -24, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_OUTLINE_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        VARIABLE_PITCH, L"Georgia");

    const HWND controls[] = {
        g_state.btnOpen, g_state.editInsights, g_state.btnSummarize,
        g_state.btnVisualize, g_state.btnRead, g_state.comboVoice, g_state.status
    };

    for (HWND h : controls) {
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontUi), TRUE);
    }

    SendMessageW(g_state.textReader, WM_SETFONT, reinterpret_cast<WPARAM>(g_state.fontReader), TRUE);
    SendMessageW(g_state.textReader, EM_SETBKGNDCOLOR, 0, RGB(253, 249, 238));
    SetWindowTextW(g_state.editInsights, L"Insight Panel\r\n\r\nRight-click a word to define it, or select text and use AI tools.");
}

void HandleAsyncResults() {
    std::vector<AsyncResult> items;
    {
        std::lock_guard<std::mutex> lock(g_state.queueMutex);
        items.swap(g_state.asyncQueue);
    }

    for (const auto& r : items) {
        switch (r.type) {
            case AsyncResult::Type::Definition:
                AppendInsight(L"Definition: " + r.auxiliary, r.text);
                SetStatus(L"Definition ready.");
                break;
            case AsyncResult::Type::Summary:
                AppendInsight(L"Summary", r.text);
                SetStatus(L"Summary ready.");
                break;
            case AsyncResult::Type::Image:
                if (!r.auxiliary.empty()) {
                    g_state.imagePath = r.auxiliary;
                    g_state.imageBitmap = std::make_unique<Gdiplus::Bitmap>(g_state.imagePath.c_str());
                    InvalidateRect(g_state.imagePanel, nullptr, TRUE);
                }
                AppendInsight(L"Visual", r.text);
                SetStatus(r.auxiliary.empty() ? L"Visual generation failed." : L"Visual ready.");
                break;
            case AsyncResult::Type::Speech: {
                if (r.text.empty() || !PathFileExistsW(r.text.c_str())) {
                    AppendInsight(L"Read Aloud", L"Failed: " + r.text);
                    SetStatus(L"Speech generation failed.");
                    break;
                }

                mciSendStringW(L"close vrtts", nullptr, 0, nullptr);
                std::wstring openCmd = L"open \"" + r.text + L"\" type mpegvideo alias vrtts";
                if (mciSendStringW(openCmd.c_str(), nullptr, 0, nullptr) == 0) {
                    mciSendStringW(L"play vrtts from 0", nullptr, 0, nullptr);
                    AppendInsight(L"Read Aloud", L"Playing voice: " + r.auxiliary);
                    SetStatus(L"Playing AI voice...");
                } else {
                    AppendInsight(L"Read Aloud", L"Could not play generated audio file.");
                    SetStatus(L"Audio playback failed.");
                }
                break;
            }
            case AsyncResult::Type::Error:
                AppendInsight(L"Error", r.text);
                SetStatus(L"Error.");
                break;
        }
    }
}

void PaintBackground(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);

    RECT rc;
    GetClientRect(hwnd, &rc);

    TRIVERTEX verts[2]{};
    verts[0].x = rc.left;
    verts[0].y = rc.top;
    verts[0].Red = 0x0F00;
    verts[0].Green = 0x1E00;
    verts[0].Blue = 0x3200;
    verts[0].Alpha = 0x0000;

    verts[1].x = rc.right;
    verts[1].y = rc.bottom;
    verts[1].Red = 0x2600;
    verts[1].Green = 0x3600;
    verts[1].Blue = 0x5300;
    verts[1].Alpha = 0x0000;

    GRADIENT_RECT gRect{0, 1};
    GradientFill(hdc, verts, 2, &gRect, 1, GRADIENT_FILL_RECT_V);

    RECT titleRc{20, 10, rc.right - 20, 50};
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(220, 235, 255));
    SelectObject(hdc, g_state.fontUi);
    DrawTextW(hdc, L"Visual Reader AI  -  Read. Understand. Imagine. Listen.", -1, &titleRc,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_state.hwnd = hwnd;

            LoadLibraryW(L"Msftedit.dll");

            g_state.btnOpen = CreateWindowExW(0, L"BUTTON", L"Load Text File",
                                              WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                              0, 0, 0, 0, hwnd,
                                              reinterpret_cast<HMENU>(IDC_BTN_OPEN),
                                              GetModuleHandleW(nullptr), nullptr);

            g_state.textReader = CreateWindowExW(WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, L"",
                                                 WS_CHILD | WS_VISIBLE | ES_MULTILINE |
                                                     ES_AUTOVSCROLL | WS_VSCROLL | ES_NOHIDESEL |
                                                     ES_READONLY,
                                                 0, 0, 0, 0, hwnd,
                                                 reinterpret_cast<HMENU>(IDC_TEXT_READER),
                                                 GetModuleHandleW(nullptr), nullptr);

            g_state.editInsights = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                                   WS_CHILD | WS_VISIBLE | ES_MULTILINE |
                                                       ES_AUTOVSCROLL | WS_VSCROLL | ES_READONLY,
                                                   0, 0, 0, 0, hwnd,
                                                   reinterpret_cast<HMENU>(IDC_EDIT_INSIGHTS),
                                                   GetModuleHandleW(nullptr), nullptr);

            g_state.imagePanel = CreateWindowExW(WS_EX_CLIENTEDGE, L"STATIC", L"",
                                                 WS_CHILD | WS_VISIBLE,
                                                 0, 0, 0, 0, hwnd,
                                                 reinterpret_cast<HMENU>(IDC_IMAGE_PANEL),
                                                 GetModuleHandleW(nullptr), nullptr);

            g_state.comboVoice = CreateWindowExW(0, L"COMBOBOX", L"",
                                                 WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST,
                                                 0, 0, 0, 0, hwnd,
                                                 reinterpret_cast<HMENU>(IDC_COMBO_VOICE),
                                                 GetModuleHandleW(nullptr), nullptr);

            g_state.btnSummarize = CreateWindowExW(0, L"BUTTON", L"Summarize Selection",
                                                   WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                                   0, 0, 0, 0, hwnd,
                                                   reinterpret_cast<HMENU>(IDC_BTN_SUMMARIZE),
                                                   GetModuleHandleW(nullptr), nullptr);

            g_state.btnVisualize = CreateWindowExW(0, L"BUTTON", L"Visualize Selection",
                                                   WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                                   0, 0, 0, 0, hwnd,
                                                   reinterpret_cast<HMENU>(IDC_BTN_VISUALIZE),
                                                   GetModuleHandleW(nullptr), nullptr);

            g_state.btnRead = CreateWindowExW(0, L"BUTTON", L"Read Aloud with AI Voice",
                                              WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                              0, 0, 0, 0, hwnd,
                                              reinterpret_cast<HMENU>(IDC_BTN_READ),
                                              GetModuleHandleW(nullptr), nullptr);

            g_state.status = CreateWindowExW(0, L"STATIC", L"Ready",
                                             WS_CHILD | WS_VISIBLE,
                                             0, 0, 0, 0, hwnd,
                                             reinterpret_cast<HMENU>(IDC_STATUS),
                                             GetModuleHandleW(nullptr), nullptr);

            const wchar_t* voices[] = {L"alloy", L"echo", L"fable", L"onyx", L"nova", L"shimmer"};
            for (const auto* voice : voices) {
                SendMessageW(g_state.comboVoice, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(voice));
            }
            SendMessageW(g_state.comboVoice, CB_SETCURSEL, 0, 0);

            SetWindowSubclass(g_state.imagePanel, ImagePanelProc, 1, 0);

            Gdiplus::GdiplusStartupInput gdiplusStartupInput;
            Gdiplus::GdiplusStartup(&g_state.gdiplusToken, &gdiplusStartupInput, nullptr);

            ApplyFontsAndStyles();
            SetReaderText(L"Load a .txt file to begin your immersive reading session.");

            return 0;
        }

        case WM_SIZE:
            UpdateLayout(LOWORD(lParam), HIWORD(lParam));
            return 0;

        case WM_COMMAND: {
            int id = LOWORD(wParam);
            switch (id) {
                case IDC_BTN_OPEN:
                    LoadTextFromDialog();
                    return 0;
                case IDC_BTN_SUMMARIZE:
                case IDM_CTX_SUMMARIZE:
                    DoSummarizeSelection();
                    return 0;
                case IDC_BTN_VISUALIZE:
                case IDM_CTX_VISUALIZE:
                    DoVisualizeSelection();
                    return 0;
                case IDC_BTN_READ:
                case IDM_CTX_READ:
                    DoReadSelection();
                    return 0;
                case IDM_CTX_DEFINE:
                    DoDefineWord(g_state.lastWord);
                    return 0;
                default:
                    return 0;
            }
        }

        case WM_CONTEXTMENU:
            if (reinterpret_cast<HWND>(wParam) == g_state.textReader) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                if (pt.x == -1 && pt.y == -1) {
                    GetCursorPos(&pt);
                }

                POINT client = pt;
                ScreenToClient(g_state.textReader, &client);
                LPARAM charPos = MAKELPARAM(client.x, client.y);
                LRESULT idx = SendMessageW(g_state.textReader, EM_CHARFROMPOS, 0, charPos);
                ShowReaderContextMenu(pt, LOWORD(idx));
                return 0;
            }
            break;

        case WM_APP_ASYNC_RESULT:
            HandleAsyncResults();
            return 0;

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctrl = reinterpret_cast<HWND>(lParam);

            if (ctrl == g_state.editInsights || ctrl == g_state.status) {
                SetBkColor(hdc, RGB(20, 26, 36));
                SetTextColor(hdc, RGB(203, 225, 255));
                static HBRUSH brush = CreateSolidBrush(RGB(20, 26, 36));
                return reinterpret_cast<INT_PTR>(brush);
            }

            if (ctrl == g_state.textReader) {
                SetBkColor(hdc, RGB(253, 249, 238));
                SetTextColor(hdc, RGB(36, 30, 22));
                static HBRUSH brushReader = CreateSolidBrush(RGB(253, 249, 238));
                return reinterpret_cast<INT_PTR>(brushReader);
            }
            break;
        }

        case WM_PAINT:
            PaintBackground(hwnd);
            return 0;

        case WM_DESTROY:
            mciSendStringW(L"close vrtts", nullptr, 0, nullptr);
            if (g_state.fontUi) DeleteObject(g_state.fontUi);
            if (g_state.fontReader) DeleteObject(g_state.fontReader);
            if (g_state.gdiplusToken) Gdiplus::GdiplusShutdown(g_state.gdiplusToken);
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kWindowClass;

    if (!RegisterClassExW(&wc)) {
        return 1;
    }

    HWND hwnd = CreateWindowExW(
        0,
        kWindowClass,
        kAppTitle,
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT,
        1440, 900,
        nullptr,
        nullptr,
        hInstance,
        nullptr);

    if (!hwnd) {
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    return 0;
}
