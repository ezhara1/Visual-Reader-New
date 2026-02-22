# Visual Reader AI (C++ / Win32)

A from-scratch native Windows desktop book/text reader built in C++ without Qt (or other UI frameworks), featuring:

- Immersive text reading view for loaded `.txt` files
- Right-click any word to get an AI-powered definition in a side panel
- Highlight selected text and:
  - summarize it,
  - generate a visual image from it,
  - read it aloud with selectable AI voice

## Tech choices

- **UI:** Win32 API + RichEdit + custom-painted panels
- **Networking:** WinHTTP
- **Image rendering:** GDI+
- **Audio playback:** MCI (`mciSendString`)
- **AI endpoints:** OpenAI-compatible REST APIs

No Qt / wxWidgets / ImGui UI framework is used.

## Project structure

- `CMakeLists.txt`
- `src/main.cpp`

## Build (Windows)

Prerequisites:

- CMake 3.20+
- Visual Studio 2022 (or MSVC build tools with C++ Desktop workload)

In PowerShell (from repo root):

```powershell
cmake -S . -B build -G "Visual Studio 17 2022"
cmake --build build --config Release
```

Run:

```powershell
.\build\Release\VisualReaderAI.exe
```

## Required environment variables

Set these before running (PowerShell examples):

```powershell
$env:OPENAI_API_KEY = "<your_api_key>"
```

Optional model/base overrides:

```powershell
$env:OPENAI_BASE_URL = "https://api.openai.com"
$env:OPENAI_CHAT_MODEL = "gpt-4o-mini"
$env:OPENAI_IMAGE_MODEL = "dall-e-3"
$env:OPENAI_TTS_MODEL = "gpt-4o-mini-tts"
```

> Security note: do **not** hardcode API keys in source code.

## Usage

1. Launch the app.
2. Click **Load Text File** and choose a `.txt` file.
3. Read in the main panel.
4. Right-click a word in the text area and select **Define ...**.
5. Highlight text and use:
   - **Summarize Selection**
   - **Visualize Selection**
   - **Read Aloud with AI Voice** (voice selectable from dropdown)

## Notes

- Text loading supports UTF-8 (with/without BOM) and UTF-16 (LE/BE BOM).
- Image and speech generation require network access to the configured AI API.
- Generated image and speech files are written to the system temp directory.
