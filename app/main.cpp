#include <gb/emulator.hpp>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include "pocket_ui.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using OptPath = std::optional<fs::path>;
using Steady = std::chrono::steady_clock;
constexpr int Width = 160, Height = 144;
constexpr auto DotsPerFrame = 70'224ull;
constexpr double FrameSeconds = double(DotsPerFrame) / 4'194'304.;
constexpr std::array<const char*, 8> buttons {"Вправо","Влево","Вверх","Вниз","A","B","Select","Start"};
constexpr std::array<int,8> buttonOrder {2,3,1,0,4,5,7,6};
constexpr std::array<SDL_Scancode, 8> defaultKeys {SDL_SCANCODE_RIGHT,SDL_SCANCODE_LEFT,SDL_SCANCODE_UP,SDL_SCANCODE_DOWN,
    SDL_SCANCODE_X,SDL_SCANCODE_Z,SDL_SCANCODE_RSHIFT,SDL_SCANCODE_RETURN};
constexpr std::array<SDL_GamepadButton, 8> defaultPad {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,SDL_GAMEPAD_BUTTON_DPAD_LEFT,
    SDL_GAMEPAD_BUTTON_DPAD_UP,SDL_GAMEPAD_BUTTON_DPAD_DOWN,SDL_GAMEPAD_BUTTON_SOUTH,SDL_GAMEPAD_BUTTON_EAST,
    SDL_GAMEPAD_BUTTON_BACK,SDL_GAMEPAD_BUTTON_START};

struct Dialog {
    std::mutex mutex;
    bool pending = false;
    OptPath path;
    std::string error;
};

void SDLCALL chosenFile(void* context, const char* const* files, int) {
    std::unique_ptr<std::shared_ptr<Dialog>> owner(static_cast<std::shared_ptr<Dialog>*>(context));
    auto& d = **owner;
    std::lock_guard lock(d.mutex);
    d.pending = false;
    if (!files) d.error = "Диалог выбора файла недоступен. Используй «Файл → Открыть по пути».";
    else if (*files && **files) d.path = fs::path(*files);
}

bool atomicWrite(const fs::path& path, const char* bytes, std::size_t count, std::string& err) {
    if (path.empty()) { err = "No writable destination."; return false; }
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) { err = "Create directory: " + ec.message(); return false; }
    const std::string pattern=path.string()+".tmp.XXXXXX";
    std::vector<char> tempName(pattern.begin(),pattern.end());
    tempName.push_back('\0');
    const int fd=mkstemp(tempName.data());
    if (fd<0) {
        err="Could not create temporary file: "+std::error_code(errno,std::generic_category()).message();
        return false;
    }
    const fs::path tmp(tempName.data());
    auto* out=fdopen(fd,"wb");
    if (!out) {
        err="Could not open temporary file: "+std::error_code(errno,std::generic_category()).message();
        close(fd);
        fs::remove(tmp, ec);
        return false;
    }
    const bool written=std::fwrite(bytes,1,count,out)==count && std::fflush(out)==0 && fsync(fd)==0;
    const bool closed=std::fclose(out)==0;
    if (!written || !closed) {
        err="Could not write "+path.filename().string();
        fs::remove(tmp, ec);
        return false;
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        err = "Could not replace " + path.filename().string() + ": " + ec.message();
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

struct App {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* screen = nullptr;
    SDL_Texture* tiles = nullptr;
    SDL_AudioStream* audio = nullptr;
    std::vector<SDL_Gamepad*> pads;
    ImGuiContext* imgui = nullptr;
    bool sdlReady = false, sdlGui = false, gpuGui = false;
    bool quitting = false, paused = false, full = false, focused = true, debugger = false, controls = false;
    bool padTab = false;
    bool pathPopup = false, quittingAfterFrame = false, quitSaveFailure = false;
    unsigned smokeFrames = 0, rendered = 0;
    int speed = 1, scale = 3, slot = 1, keyCapture = -1, padCapture = -1;
    int memAddr = 0xC000, breakAddr = 0;
    float volume = 0.6f;
    double fps = 0.;
    std::array<SDL_Scancode, 8> keys = defaultKeys;
    std::array<SDL_GamepadButton, 8> padKeys = defaultPad;
    decltype(keys) draftKeys = defaultKeys;
    decltype(padKeys) draftPad = defaultPad;
    std::string controlsNote;
    std::array<char,4096> pathField{};
    std::array<std::uint32_t, 128*192> tilePixels{};
    std::array<bool, 8> prevInput{};
    std::set<std::uint16_t> breaks;
    std::optional<std::uint16_t> ignoreBreakpointOnce;
    fs::path current, prefs;
    std::vector<fs::path> recent;
    std::shared_ptr<Dialog> picker = std::make_shared<Dialog>();
    std::string status, problem;
    Steady::time_point lastBattery = Steady::now();
    gb::Emulator emu;

    ~App() {
        for (auto* p : pads) SDL_CloseGamepad(p);
        if (audio) SDL_DestroyAudioStream(audio);
        if (gpuGui) ImGui_ImplSDLRenderer3_Shutdown();
        if (sdlGui) ImGui_ImplSDL3_Shutdown();
        if (imgui) ImGui::DestroyContext(imgui);
        if (tiles) SDL_DestroyTexture(tiles);
        if (screen) SDL_DestroyTexture(screen);
        if (renderer) SDL_DestroyRenderer(renderer);
        if (window) SDL_DestroyWindow(window);
        if (sdlReady) SDL_Quit();
    }
    bool init() {
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) return false;
        sdlReady = true;
        if (char* p = SDL_GetPrefPath("GameBoyEmulator","Desktop")) { prefs = fs::path(p); SDL_free(p); }
        loadPrefs();
        const int openingWide = std::max(680, Width*scale);
        const int openingHigh = std::max(540, Height*scale+57);
        if (!SDL_CreateWindowAndRenderer("Game Boy Color", openingWide,openingHigh,
                SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY,&window,&renderer)) return false;
        SDL_SetWindowMinimumSize(window,480,390);
        if (!smokeFrames) SDL_SetRenderVSync(renderer,1);
        screen = SDL_CreateTexture(renderer,SDL_PIXELFORMAT_ARGB8888,SDL_TEXTUREACCESS_STREAMING,Width,Height);
        tiles = SDL_CreateTexture(renderer,SDL_PIXELFORMAT_ARGB8888,SDL_TEXTUREACCESS_STREAMING,128,192);
        if (!screen || !tiles) return false;
        SDL_SetTextureScaleMode(screen,SDL_SCALEMODE_NEAREST);
        SDL_SetTextureScaleMode(tiles,SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(screen,SDL_BLENDMODE_NONE);
        SDL_SetTextureBlendMode(tiles,SDL_BLENDMODE_NONE);
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            status = "Audio unavailable: " + std::string(SDL_GetError());
        } else {
            SDL_AudioSpec spec{};
            spec.format = SDL_AUDIO_S16;
            spec.channels = 2;
            spec.freq = 48'000;
            audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&spec,nullptr,nullptr);
            if (audio) {
                SDL_SetAudioStreamGain(audio,volume);
                SDL_ResumeAudioStreamDevice(audio);
            } else status = "Audio unavailable: " + std::string(SDL_GetError());
        }
        int count = 0;
        if (auto* ids = SDL_GetGamepads(&count)) {
            for (int i=0;i<count;++i) openPad(ids[i]);
            SDL_free(ids);
        }
        SDL_SetEventEnabled(SDL_EVENT_DROP_FILE,true);
        IMGUI_CHECKVERSION();
        imgui = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::StyleColorsDark();
        pocket::style();
        // Window coordinates are logical pixels; the SDL renderer scales the framebuffer for Retina.
        if (const auto* base=SDL_GetBasePath()) {
            const auto font=(fs::path(base)/"Roboto-Medium.ttf").string();
            std::error_code ec;
            if (fs::exists(font,ec)) ImGui::GetIO().Fonts->AddFontFromFileTTF(font.c_str(),16.f);
            else SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,"Missing UI font: %s",font.c_str());
        }
        sdlGui = ImGui_ImplSDL3_InitForSDLRenderer(window,renderer);
        if (!sdlGui) return false;
        gpuGui = ImGui_ImplSDLRenderer3_Init(renderer);
        emu.realtimeRtc(true);
        return gpuGui;
    }

    void loadPrefs() {
        if (prefs.empty()) return;
        std::ifstream in(prefs/"desktop.conf");
        std::string version;
        if (!(in >> version) || version != "gb-desktop-1") return;
        int newScale=3; float newVolume=.6f;
        if (!(in >> newScale >> newVolume)) return;
        scale = std::clamp(newScale,1,8);
        if (std::isfinite(newVolume)) volume = std::clamp(newVolume,0.f,1.f);
        for (auto& k : keys) {
            int v=0;
            if (!(in >> v)) return;
            if (v>SDL_SCANCODE_UNKNOWN && v<SDL_SCANCODE_COUNT) k=static_cast<SDL_Scancode>(v);
        }
        for (auto& b : padKeys) {
            int v=0;
            if (!(in >> v)) return;
            if (v>=0 && v<SDL_GAMEPAD_BUTTON_COUNT) b=static_cast<SDL_GamepadButton>(v);
        }
        for (std::string value; recent.size()<8 && in>>std::quoted(value); )
            if (!value.empty() && value.size()<=4096) recent.emplace_back(value);
    }
    bool savePrefs() {
        if (smokeFrames) return true;
        if (prefs.empty()) return false;
        std::ostringstream s;
        s << "gb-desktop-1\n" << scale << ' ' << volume << '\n';
        for (const auto key : keys) s << int(key) << ' ';
        s << '\n';
        for (const auto key : padKeys) s << int(key) << ' ';
        s << '\n';
        for (const auto& p : recent) s << std::quoted(p.string()) << '\n';
        const auto data=s.str();
        std::string err;
        if (atomicWrite(prefs/"desktop.conf",data.data(),data.size(),err)) return true;
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,"%s",err.c_str());
        return false;
    }
    void openPad(SDL_JoystickID which) {
        if (std::any_of(pads.begin(),pads.end(),[&](SDL_Gamepad* p){return SDL_GetGamepadID(p)==which;})) return;
        if (auto* p=SDL_OpenGamepad(which)) pads.push_back(p);
    }
    void closePad(SDL_JoystickID which) {
        const auto it=std::find_if(pads.begin(),pads.end(),[&](SDL_Gamepad* p){return SDL_GetGamepadID(p)==which;});
        if (it!=pads.end()) { SDL_CloseGamepad(*it); pads.erase(it); }
    }
    void chooseFile() {
        {
            std::lock_guard lock(picker->mutex);
            if (picker->pending) return;
            picker->pending=true;
        }
        static const SDL_DialogFileFilter filter[]={{"Game Boy ROMs","gb;gbc"},{"All files","*"}};
        SDL_ShowOpenFileDialog(chosenFile,new std::shared_ptr<Dialog>(picker),window,filter,2,nullptr,false);
    }
    void pickResult() {
        OptPath p;
        std::string e;
        {
            std::lock_guard lock(picker->mutex);
            p.swap(picker->path);
            e.swap(picker->error);
        }
        if (!e.empty()) problem=std::move(e);
        if (p) open(*p);
    }
    void muteQueue() { if (audio) SDL_ClearAudioStream(audio); }
    void clearInput() {
        for (std::size_t i=0;i<prevInput.size();++i) if (prevInput[i]) {
            emu.setButton(static_cast<gb::Button>(i),false);
            prevInput[i]=false;
        }
    }
    void open(const fs::path& path) {
        if (path.empty()) return;
        std::string err;
        if (emu.loaded() && !emu.flushBattery(err)) { problem="Current game could not be saved: "+err; return; }
        if (!emu.loadRomFile(path,err)) { problem=err; return; }
        std::error_code ec;
        const auto absolute=fs::absolute(path,ec);
        current=ec ? path : absolute.lexically_normal();
        recent.erase(std::remove(recent.begin(),recent.end(),current),recent.end());
        recent.insert(recent.begin(),current);
        if (recent.size()>8) recent.resize(8);
        savePrefs();
        clearInput();
        paused=false;
        ignoreBreakpointOnce.reset();
        muteQueue();
        lastBattery=Steady::now();
        status="Loaded "+current.filename().string()+(emu.color() ? " [CGB]" : " [DMG]");
        if (!err.empty()) status += " | Save warning: "+err;
        SDL_SetWindowTitle(window,("Game Boy Color | "+current.filename().string()).c_str());
    }
    void reset() {
        if (!emu.loaded()) return;
        std::string err;
        if (!emu.flushBattery(err)) { problem=err; return; }
        emu.reset();
        clearInput();
        ignoreBreakpointOnce.reset();
        muteQueue();
        status="Reset";
    }
    fs::path snapshotPath() {
        auto dir=emu.dataDirectory();
        return dir.empty() ? fs::path{} : dir/("slot-"+std::to_string(slot)+".state");
    }
    void saveSlot() {
        if (!emu.loaded()) return;
        const auto bytes=emu.saveState();
        std::string err;
        if (bytes.empty()) { problem="The emulator did not return a snapshot."; return; }
        if (!atomicWrite(snapshotPath(),reinterpret_cast<const char*>(bytes.data()),bytes.size(),err)) problem=std::move(err);
        else status="Saved slot "+std::to_string(slot);
    }
    void loadSlot() {
        if (!emu.loaded()) return;
        const auto p=snapshotPath();
        std::error_code ec;
        const auto size=fs::file_size(p,ec);
        if (ec || size==0 || size>16*1024*1024) { problem="Slot "+std::to_string(slot)+" is missing or invalid."; return; }
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        std::ifstream file(p,std::ios::binary);
        if (!file.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(size))) {
            problem="Could not read slot "+std::to_string(slot);
            return;
        }
        std::string err;
        if (!emu.loadState(bytes,err)) problem=std::move(err);
        else {
            // The snapshot includes JOYP state. Force resynchronization with current input.
            for (std::size_t i=0;i<prevInput.size();++i) emu.setButton(static_cast<gb::Button>(i),false);
            prevInput.fill(false);
            muteQueue();
            ignoreBreakpointOnce.reset();
            status="Loaded slot "+std::to_string(slot);
        }
    }
    void togglePause() {
        paused=!paused;
        if (!paused && emu.loaded() && breaks.contains(emu.pc())) ignoreBreakpointOnce=emu.pc();
        muteQueue();
    }
    void fullscreen() {
        if (SDL_SetWindowFullscreen(window,!full)) full=!full;
        else problem=SDL_GetError();
    }
    void setScale(int s) {
        scale=s;
        if (!full) SDL_SetWindowSize(window,std::max(360,Width*scale),std::max(300,Height*scale+48));
        savePrefs();
    }
    void openControls() {
        controls=true;
        draftKeys=keys;
        draftPad=padKeys;
        controlsNote.clear();
        keyCapture=padCapture=-1;
        clearInput();
        muteQueue();
    }
    void closeControls() {
        controls=false;
        keyCapture=padCapture=-1;
        controlsNote.clear();
    }
    void commitControls() {
        const auto oldKeys=keys;
        const auto oldPad=padKeys;
        keys=draftKeys;
        padKeys=draftPad;
        if (savePrefs()) closeControls();
        else {
            keys=oldKeys; padKeys=oldPad;
            controlsNote="Не удалось записать настройки. Изменения ещё не применены.";
        }
    }
    template<typename T>
    void assignButton(std::array<T,8>& draft,int index,T value) {
        const auto i=static_cast<std::size_t>(index);
        const auto other=std::find(draft.begin(),draft.end(),value);
        controlsNote="Нажми «Сохранить», чтобы применить раскладку.";
        if (other!=draft.end() && other!=draft.begin()+index && draft[i]!=value) {
            const auto j=static_cast<std::size_t>(other-draft.begin());
            std::swap(draft[i],*other);
            controlsNote=std::string(buttons[i])+" и "+buttons[j]+" поменялись назначениями.";
        } else draft[i]=value;
    }
    void events() {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type==SDL_EVENT_QUIT || e.type==SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                quittingAfterFrame=true;
            } else if (e.type==SDL_EVENT_DROP_FILE && e.drop.data) {
                if (!controls) open(fs::path(e.drop.data));
            } else if (e.type==SDL_EVENT_WINDOW_FOCUS_LOST) {
                focused=false; clearInput();
            } else if (e.type==SDL_EVENT_WINDOW_FOCUS_GAINED) {
                focused=true;
            } else if (e.type==SDL_EVENT_GAMEPAD_ADDED) {
                openPad(e.gdevice.which);
            } else if (e.type==SDL_EVENT_GAMEPAD_REMOVED) {
                closePad(e.gdevice.which);
            } else if (e.type==SDL_EVENT_GAMEPAD_BUTTON_DOWN && controls && focused && padCapture>=0
                       && e.gbutton.button<SDL_GAMEPAD_BUTTON_COUNT) {
                assignButton(draftPad,padCapture,static_cast<SDL_GamepadButton>(e.gbutton.button));
                padCapture=-1;
            } else if (e.type==SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                const auto k=e.key.scancode;
                if (controls) {
                    if (k==SDL_SCANCODE_ESCAPE && (keyCapture>=0 || padCapture>=0)) {
                        keyCapture=padCapture=-1;
                    } else if (k==SDL_SCANCODE_ESCAPE) {
                        closeControls();
                    } else if (keyCapture>=0 && focused && k>SDL_SCANCODE_UNKNOWN && k<SDL_SCANCODE_COUNT) {
                        assignButton(draftKeys,keyCapture,k);
                        keyCapture=-1;
                    }
                } else if (!ImGui::GetIO().WantCaptureKeyboard) {
                    const bool cmd=(e.key.mod & (SDL_KMOD_CTRL|SDL_KMOD_GUI))!=0;
                    if (cmd && k==SDL_SCANCODE_O) chooseFile();
                    else if (std::find(keys.begin(),keys.end(),k)==keys.end()) {
                        if (k==SDL_SCANCODE_F5) saveSlot();
                        else if (k==SDL_SCANCODE_F9) loadSlot();
                        else if (k==SDL_SCANCODE_F11) fullscreen();
                        else if (k==SDL_SCANCODE_P && emu.loaded()) togglePause();
                    }
                }
            }
        }
        pickResult();
    }
    void gameInput() {
        if (!emu.loaded() || controls) return;
        const bool keyboard=focused&&!ImGui::GetIO().WantCaptureKeyboard&&keyCapture<0&&padCapture<0;
        const bool gamepad=focused&&padCapture<0&&keyCapture<0;
        int keyCount=0;
        const bool* held=SDL_GetKeyboardState(&keyCount);
        std::array<bool,8> input{};
        if (keyboard && held)
            for (std::size_t i=0;i<input.size();++i) input[i]=keys[i]>0 && int(keys[i])<keyCount && held[keys[i]];
        if (gamepad) for (auto* p : pads) {
            for (std::size_t i=0;i<input.size();++i) input[i]=input[i]||SDL_GetGamepadButton(p,padKeys[i]);
            const auto x=SDL_GetGamepadAxis(p,SDL_GAMEPAD_AXIS_LEFTX), y=SDL_GetGamepadAxis(p,SDL_GAMEPAD_AXIS_LEFTY);
            input[0]|=x>16000; input[1]|=x<-16000; input[2]|=y<-16000; input[3]|=y>16000;
        }
        if (input[0]&&input[1]) input[0]=input[1]=false;
        if (input[2]&&input[3]) input[2]=input[3]=false;
        for (std::size_t i=0;i<input.size();++i) if (input[i]!=prevInput[i])
            emu.setButton(static_cast<gb::Button>(i),input[i]);
        prevInput=input;
    }
    void runOneFrame() {
        if (breaks.empty()) { emu.runFrame(); return; }
        const auto start=emu.clockDots();
        const auto frame=emu.frameCount();
        for (unsigned instr=0;instr<80'000 && emu.clockDots()-start<DotsPerFrame && emu.frameCount()==frame;++instr) {
            const auto pc=emu.pc();
            const bool skip=ignoreBreakpointOnce && *ignoreBreakpointOnce==pc;
            ignoreBreakpointOnce.reset();
            if (!skip && breaks.contains(pc)) {
                paused=true;
                debugger=true;
                muteQueue();
                char text[64]{};
                std::snprintf(text,sizeof text,"Breakpoint at $%04X",unsigned(pc));
                status=text;
                break;
            }
            emu.stepInstruction();
        }
    }
    void handleAudio() {
        std::array<std::int16_t,4096> samples;
        std::size_t count{};
        while ((count=emu.readAudio(samples))!=0) {
            if (audio && !paused && !controls && speed==1 && SDL_GetAudioStreamQueued(audio)>=0 && SDL_GetAudioStreamQueued(audio)<32'768) {
                if (!SDL_PutAudioStreamData(audio,samples.data(),static_cast<int>(count*sizeof(std::int16_t)))) {
                    status="Audio queue failed";
                }
            }
        }
    }
    void changeSpeed(int newSpeed) {
        if (speed!=newSpeed) { speed=newSpeed; muteQueue(); }
    }
    void menus() {
        if (!ImGui::BeginMainMenuBar()) return;
        if (controls) {
            if (ImGui::MenuItem("Отмена")) closeControls();
            ImGui::EndMainMenuBar();
            return;
        }
        if (ImGui::BeginMenu("Файл")) {
            if (ImGui::MenuItem("Открыть игру…", "Ctrl/Cmd+O")) chooseFile();
            if (ImGui::MenuItem("Открыть по пути…")) pathPopup=true;
            if (ImGui::BeginMenu("Недавние игры",!recent.empty())) {
                // Opening a ROM mutates recent; wait until drawing the list is done.
                OptPath selected;
                for (std::size_t i=0;i<recent.size();++i) {
                    ImGui::PushID(static_cast<int>(i));
                    if (ImGui::MenuItem(recent[i].filename().string().c_str())) selected=recent[i];
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",recent[i].string().c_str());
                    ImGui::PopID();
                }
                ImGui::EndMenu();
                if (selected) open(*selected);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Выйти")) quittingAfterFrame=true;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Эмуляция")) {
            if (ImGui::MenuItem(paused ? "Продолжить" : "Пауза","P",false,emu.loaded())) togglePause();
            if (ImGui::MenuItem("Перезапустить игру",nullptr,false,emu.loaded())) reset();
            if (ImGui::BeginMenu("Скорость")) {
                for (const int s : {1,2,4}) {
                    const std::string t=std::to_string(s)+"x";
                    if (ImGui::MenuItem(t.c_str(),nullptr,speed==s)) changeSpeed(s);
                }
                ImGui::EndMenu();
            }
            if (ImGui::SliderFloat("Громкость",&volume,0.f,1.f,"%.2f",ImGuiSliderFlags_AlwaysClamp)) {
                if (audio) SDL_SetAudioStreamGain(audio,volume);
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) savePrefs();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Вид")) {
            if (ImGui::MenuItem("На весь экран","F11",full)) fullscreen();
            if (ImGui::BeginMenu("Масштаб")) {
                for (int s=1;s<=8;++s) {
                    const std::string t=std::to_string(s)+"x";
                    if (ImGui::MenuItem(t.c_str(),nullptr,s==scale)) setScale(s);
                }
                ImGui::EndMenu();
            }
            ImGui::MenuItem("Отладчик",nullptr,&debugger);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Снимки",emu.loaded())) {
            if (ImGui::BeginMenu("Слот")) {
                for (int s=1;s<=10;++s) {
                    const std::string t="Slot "+std::to_string(s);
                    if (ImGui::MenuItem(t.c_str(),nullptr,slot==s)) slot=s;
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Сохранить снимок","F5")) saveSlot();
            if (ImGui::MenuItem("Загрузить снимок","F9")) loadSlot();
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Управление")) openControls();
        ImGui::EndMainMenuBar();
    }
    void dialogs() {
        if (pathPopup) { ImGui::OpenPopup("Открыть игру по пути"); pathPopup=false; }
        if (ImGui::BeginPopupModal("Открыть игру по пути",nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::SetNextItemWidth(std::min(480.f,ImGui::GetMainViewport()->WorkSize.x-100.f));
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            const bool enter=ImGui::InputText("Путь",pathField.data(),pathField.size(),ImGuiInputTextFlags_EnterReturnsTrue);
            if (enter || ImGui::Button("Открыть")) {
                if (pathField[0]) { auto path=fs::path(pathField.data()); ImGui::CloseCurrentPopup(); open(path); }
            }
            ImGui::SameLine();
            if (ImGui::Button("Отмена")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (!problem.empty() && !ImGui::IsPopupOpen("Сообщение Game Boy Color")) ImGui::OpenPopup("Сообщение Game Boy Color");
        if (ImGui::BeginPopupModal("Сообщение Game Boy Color",nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::PushTextWrapPos(420.f);
            ImGui::TextUnformatted(problem.c_str());
            ImGui::PopTextWrapPos();
            if (ImGui::Button("Понятно")) { quitSaveFailure=false; problem.clear(); ImGui::CloseCurrentPopup(); }
            if (quitSaveFailure) {
                ImGui::SameLine();
                if (ImGui::Button("Выйти без сохранения")) { quitting=true; ImGui::CloseCurrentPopup(); }
            }
            ImGui::EndPopup();
        }
    }
    static const char* keyName(SDL_Scancode code) {
        switch (code) {
        case SDL_SCANCODE_UP: return "Стрелка вверх";
        case SDL_SCANCODE_DOWN: return "Стрелка вниз";
        case SDL_SCANCODE_LEFT: return "Стрелка влево";
        case SDL_SCANCODE_RIGHT: return "Стрелка вправо";
        case SDL_SCANCODE_RSHIFT: return "Правый Shift";
        case SDL_SCANCODE_LSHIFT: return "Левый Shift";
        case SDL_SCANCODE_SPACE: return "Пробел";
        case SDL_SCANCODE_RETURN: return "Enter";
        default: {
            const char* text=SDL_GetScancodeName(code);
            return text && *text ? text : "Не назначено";
        }
        }
    }
    const char* padName(SDL_GamepadButton code) const {
        if (!pads.empty()) switch (SDL_GetGamepadButtonLabel(pads.front(),code)) {
            case SDL_GAMEPAD_BUTTON_LABEL_A: return "A";
            case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
            case SDL_GAMEPAD_BUTTON_LABEL_X: return "X";
            case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
            case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return "Крестик";
            case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return "Круг";
            case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return "Квадрат";
            case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return "Треугольник";
            default: break;
        }
        switch (code) {
            case SDL_GAMEPAD_BUTTON_SOUTH: return "Нижняя кнопка";
            case SDL_GAMEPAD_BUTTON_EAST: return "Правая кнопка";
            case SDL_GAMEPAD_BUTTON_WEST: return "Левая кнопка";
            case SDL_GAMEPAD_BUTTON_NORTH: return "Верхняя кнопка";
            case SDL_GAMEPAD_BUTTON_DPAD_UP: return "Крестовина вверх";
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "Крестовина вниз";
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "Крестовина влево";
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "Крестовина вправо";
            case SDL_GAMEPAD_BUTTON_START: return "Start / Menu";
            case SDL_GAMEPAD_BUTTON_BACK: return "Back / View";
            case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "Левый бампер";
            case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return "Правый бампер";
            case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "Нажатие левого стика";
            case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "Нажатие правого стика";
            default: {
                const auto* name=SDL_GetGamepadStringForButton(code);
                return name ? name : "Не назначено";
            }
        }
    }
    void controlWindow() {
        const auto& vp=*ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp.WorkPos);
        ImGui::SetNextWindowSize(vp.WorkSize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,0.f);
        if (ImGui::Begin("###controls",nullptr,ImGuiWindowFlags_NoDecoration|
                         ImGuiWindowFlags_NoMove|ImGuiWindowFlags_NoSavedSettings)) {
            const float available=ImGui::GetContentRegionAvail().x;
            const float width=std::min(available,660.f);
            const float offset=ImGui::GetCursorPosX()+std::max(0.f,(available-width)*.5f);
            ImGui::SetCursorPosX(offset);
            if (ImGui::BeginChild("###control-body",{width,0},ImGuiChildFlags_None)) {
                ImGui::PushFont(nullptr,28.f);
                ImGui::TextUnformatted("Управление");
                ImGui::PopFont();
                ImGui::TextColored(pocket::muted,"%s",emu.loaded()
                    ? "Игра приостановлена, пока открыт этот экран."
                    : "Посмотри, какие кнопки назначены, или выбери свои.");
                if (pocket::button("Клавиатура",{122,32},!padTab) && padTab) {
                    padTab=false; keyCapture=padCapture=-1;
                }
                ImGui::SameLine();
                if (pocket::button("Геймпад",{104,32},padTab) && !padTab) {
                    padTab=true; keyCapture=padCapture=-1;
                }
                if (padTab) {
                    ImGui::TextColored(pocket::muted,"%s",pads.empty() ? "Геймпад не подключён. Подключи его для настройки."
                        : "Геймпад подключён. Левый стик тоже управляет движением.");
                }
                const auto flags=ImGuiTableFlags_BordersOuter|ImGuiTableFlags_RowBg|ImGuiTableFlags_SizingStretchProp;
                if (ImGui::BeginTable("###bindings",2,flags)) {
                    ImGui::TableSetupColumn("Кнопка Game Boy",ImGuiTableColumnFlags_WidthStretch,1.f);
                    ImGui::TableSetupColumn("Назначено",ImGuiTableColumnFlags_WidthStretch,1.3f);
                    ImGui::TableHeadersRow();
                    for (int i:buttonOrder) {
                        ImGui::PushID(i);
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(buttons[i]);
                        ImGui::TableNextColumn();
                        const bool capturing=(padTab ? padCapture : keyCapture)==i;
                        const char* text=padTab ? padName(draftPad[i]) : keyName(draftKeys[i]);
                        if (capturing) text=padTab ? "Нажми кнопку геймпада…" : "Нажми новую клавишу…";
                        const auto label=std::string(text)+"###binding";
                        ImGui::BeginDisabled(padTab && pads.empty() && !capturing);
                        if (pocket::button(label.c_str(),{-1,0},capturing)) {
                            keyCapture=padTab ? -1 : i;
                            padCapture=padTab ? i : -1;
                            controlsNote.clear();
                        }
                        ImGui::EndDisabled();
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                const bool capture=keyCapture>=0 || padCapture>=0;
                const char* hint=capture ? "Esc отменяет переназначение." : (controlsNote.empty()
                    ? "Нажми на назначенную кнопку справа, чтобы изменить её." : controlsNote.c_str());
                ImGui::PushStyleColor(ImGuiCol_Text,capture ? pocket::moss : pocket::muted);
                ImGui::TextWrapped("%s",hint);
                ImGui::PopStyleColor();
                if (pocket::button("По умолчанию")) {
                    if (padTab) draftPad=defaultPad;
                    else draftKeys=defaultKeys;
                    keyCapture=padCapture=-1;
                    controlsNote="Стандартные кнопки восстановлены. Нажми «Сохранить».";
                }
                ImGui::SameLine();
                if (pocket::button("Отмена")) closeControls();
                ImGui::SameLine();
                const bool dirty=draftKeys!=keys || draftPad!=padKeys;
                ImGui::BeginDisabled(!dirty || capture);
                if (pocket::button("Сохранить",{118,0},true)) commitControls();
                ImGui::EndDisabled();
            }
            ImGui::EndChild();
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }
    void refreshTiles() {
        constexpr std::array<std::uint32_t,4> gray {0xFFEBEFE0u,0xFFB5BFABu,0xFF657569u,0xFF26362Du};
        for (unsigned i=0;i<384;++i) for (unsigned y=0;y<8;++y) {
            const auto addr=static_cast<std::uint16_t>(0x8000+i*16+2*y);
            const unsigned lo=emu.peek(addr), hi=emu.peek(static_cast<std::uint16_t>(addr+1));
            const auto row=(i/16*8+y)*128+i%16*8;
            for (unsigned x=0;x<8;++x) {
                const unsigned bit=7-x;
                tilePixels[row+x]=gray[((lo>>bit)&1) | (((hi>>bit)&1)<<1)];
            }
        }
        SDL_UpdateTexture(tiles,nullptr,tilePixels.data(),128*int(sizeof(std::uint32_t)));
    }
    void debugWindow() {
        if (!debugger) return;
        ImGui::SetNextWindowSize(ImVec2(470,620),ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Debugger",&debugger)) {
            ImGui::Text("%.1f FPS | %s",fps, paused?"paused":"running");
            if (!emu.loaded()) {
                ImGui::TextUnformatted("Open a ROM to inspect it.");
                ImGui::End();
                return;
            }
            if (ImGui::Button(paused?"Resume":"Pause")) togglePause();
            ImGui::SameLine();
            if (ImGui::Button("Step instruction")) {
                if (!paused) { paused=true; muteQueue(); }
                ignoreBreakpointOnce.reset();
                emu.stepInstruction();
            }
            const auto r=emu.registers();
            ImGui::Text("AF %02X%02X   BC %02X%02X   DE %02X%02X   HL %02X%02X",
                unsigned(r.a),unsigned(r.f),unsigned(r.b),unsigned(r.c),unsigned(r.d),unsigned(r.e),unsigned(r.h),unsigned(r.l));
            ImGui::Text("PC %04X  SP %04X  IME %d  HALT %d  FRAME %llu",
                unsigned(r.pc),unsigned(r.sp),int(r.ime),int(r.halted),static_cast<unsigned long long>(emu.frameCount()));
            if (ImGui::CollapsingHeader("Breakpoints",ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::SetNextItemWidth(120);
                ImGui::InputInt("Address##break",&breakAddr,0,0,ImGuiInputTextFlags_CharsHexadecimal);
                ImGui::SameLine();
                if (ImGui::Button("Add")) breaks.insert(static_cast<std::uint16_t>(breakAddr));
                ImGui::SameLine();
                if (ImGui::Button("Add PC")) breaks.insert(r.pc);
                std::optional<std::uint16_t> remove;
                for (const auto bp: breaks) {
                    ImGui::PushID(int(bp));
                    ImGui::Text("$%04X",unsigned(bp)); ImGui::SameLine();
                    if (ImGui::SmallButton("Remove")) remove=bp;
                    ImGui::PopID();
                }
                if (remove) breaks.erase(*remove);
            }
            if (ImGui::CollapsingHeader("Memory",ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::SetNextItemWidth(100);
                ImGui::InputInt("Address##mem",&memAddr,0,0,ImGuiInputTextFlags_CharsHexadecimal);
                ImGui::SameLine(); if (ImGui::Button("Go to PC")) memAddr=int(r.pc);
                ImGui::SameLine(); if (ImGui::Button("-0x80")) memAddr=std::max(0,memAddr-0x80);
                ImGui::SameLine(); if (ImGui::Button("+0x80")) memAddr=std::min(0xffff,memAddr+0x80);
                const auto base=static_cast<std::uint16_t>(memAddr&0xfff0);
                for (unsigned y=0;y<8;++y) {
                    char line[80],ascii[17]{};
                    auto addr=static_cast<std::uint16_t>(base+16*y);
                    std::snprintf(line,sizeof line,"%04X:",unsigned(addr));
                    for (unsigned x=0;x<16;++x) {
                        const unsigned v=emu.peek(static_cast<std::uint16_t>(addr+x));
                        std::snprintf(line+5+3*x,sizeof line-(5+3*x)," %02X",v);
                        ascii[x]=v>=32&&v<127?static_cast<char>(v):'.';
                    }
                    ImGui::Text("%s  %s",line,ascii);
                }
            }
            if (ImGui::CollapsingHeader("Tile data (visible VRAM bank)")) {
                refreshTiles();
                ImGui::Image((ImTextureID)(intptr_t)tiles,ImVec2(256,384));
            }
            if (ImGui::CollapsingHeader("Serial output")) {
                auto serial=emu.serialOutput();
                if (serial.size()>4096) serial.erase(0,serial.size()-4096);
                ImGui::PushTextWrapPos();
                ImGui::TextUnformatted(serial.data(),serial.data()+serial.size());
                ImGui::PopTextWrapPos();
            }
        }
        ImGui::End();
    }
    void welcomeScreen() {
        const auto space=ImGui::GetContentRegionAvail();
        const float width=std::min(space.x,706.f);
        const float height=std::clamp(space.y*.53f,111.f,340.f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX()+std::max(0.f,(space.x-width)*.5f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg,pocket::bg);
        if (ImGui::BeginChild("###welcome",{width,0},ImGuiChildFlags_None)) {
            ImGui::Dummy({0,5});
            pocket::lcd(width,height);
            ImGui::Spacing();
            pocket::centerText("ВСТАВЬ КАРТРИДЖ",width,space.y<410 ? 24.f : 30.f);
            pocket::centerText("Выбери или перетащи файл .gb или .gbc",width,0,pocket::muted);
            ImGui::Spacing();
            const float buttonWidth=std::min(215.f,(width-8.f)*.5f);
            ImGui::SetCursorPosX(std::max(0.f,(width-2.f*buttonWidth-8.f)*.5f));
            if (pocket::button("Открыть игру…",{buttonWidth,43},true)) chooseFile();
            ImGui::SameLine(0,8);
            if (pocket::button("Управление",{buttonWidth,43})) openControls();
            ImGui::Spacing();
            if (!recent.empty() && space.y>=440) {
                ImGui::SetCursorPosX(std::max(0.f,(width-220.f)*.5f));
                if (pocket::button("Открыть последнюю игру",{220,0})) {
                    const auto path=recent.front();
                    open(path);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",recent.empty() ? "" : recent.front().filename().string().c_str());
            } else pocket::centerText("Клавиатура  ·  Геймпад",width,0,pocket::muted);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }
    void mainScreen() {
        const auto& vp=*ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp.WorkPos);
        ImGui::SetNextWindowSize(vp.WorkSize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,0.f);
        const auto flags=ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoResize|ImGuiWindowFlags_NoMove|
                         ImGuiWindowFlags_NoScrollWithMouse|ImGuiWindowFlags_NoScrollbar|ImGuiWindowFlags_NoBringToFrontOnFocus;
        if (ImGui::Begin("###screen",nullptr,flags)) {
            if (emu.loaded()) {
                auto space=ImGui::GetContentRegionAvail();
                space.y-=2.f*ImGui::GetTextLineHeightWithSpacing();
                float ratio=std::min(space.x/float(Width),space.y/float(Height));
                if (!full) ratio=std::min(ratio,static_cast<float>(scale));
                if (ratio>=1.f) ratio=std::floor(ratio);
                ratio=std::max(.25f,ratio);
                const float w=Width*ratio, h=Height*ratio;
                const auto pos=ImGui::GetCursorPos();
                ImGui::SetCursorPos(ImVec2(pos.x+std::max(0.f,(space.x-w)/2),pos.y+std::max(0.f,(space.y-h)/2)));
                ImGui::Image((ImTextureID)(intptr_t)screen,ImVec2(w,h));
                if (paused) ImGui::TextUnformatted("Пауза");
                else if (speed!=1) ImGui::Text("Скорость %dx (звук выключен)",speed);
                if (!status.empty()) ImGui::TextUnformatted(status.c_str());
            } else {
                welcomeScreen();
            }
        }
        ImGui::End(); ImGui::PopStyleVar();
    }
    bool render() {
        if (emu.loaded() && !SDL_UpdateTexture(screen,nullptr,emu.framebuffer().data(),Width*int(sizeof(std::uint32_t)))) return false;
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        menus();
        if (controls) controlWindow();
        else {
            mainScreen();
            if (!controls) debugWindow();
        }
        dialogs();
        ImGui::Render();
        const ImGuiIO& io=ImGui::GetIO();
        const bool ok=SDL_SetRenderScale(renderer,io.DisplayFramebufferScale.x,io.DisplayFramebufferScale.y)
            && SDL_SetRenderDrawColor(renderer,22,22,25,255) && SDL_RenderClear(renderer);
        if (!ok) return false;
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(),renderer);
        return SDL_RenderPresent(renderer);
    }
    int loop() {
        auto last=Steady::now();
        double credit=0.;
        while (!quitting) {
            events();
            gameInput();
            const auto now=Steady::now();
            const double elapsed=std::clamp(std::chrono::duration<double>(now-last).count(),0.,.1);
            last=now;
            if (elapsed>0.) fps=fps==0. ? 1./elapsed : fps*.92 + .08/elapsed;
            if (emu.loaded()) {
                if (!paused && !controls && !quittingAfterFrame) {
                    credit=std::min(credit+elapsed*double(speed),FrameSeconds*8.);
                    if (smokeFrames && credit<FrameSeconds) credit=FrameSeconds;
                    while (credit>=FrameSeconds && !paused) {
                        runOneFrame();
                        credit-=FrameSeconds;
                        handleAudio();
                    }
                } else { credit=0.; handleAudio(); }
                if (now-lastBattery>=std::chrono::seconds(5)) {
                    std::string err;
                    if (!emu.flushBattery(err)) { status="Battery save failed: "+err; }
                    lastBattery=now;
                }
            } else credit=0.;
            if (!render()) { SDL_LogError(SDL_LOG_CATEGORY_RENDER,"Render: %s",SDL_GetError()); return 3; }
            ++rendered;
            if (smokeFrames && rendered>=smokeFrames) quittingAfterFrame=true;
            if (quittingAfterFrame) {
                std::string e;
                if (emu.loaded() && !emu.flushBattery(e)) {
                    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,"Cannot persist save: %s",e.c_str());
                    if (smokeFrames) return 4;
                    quittingAfterFrame=false;
                    problem="Could not save before quitting: "+e;
                    quitSaveFailure=true;
                } else quitting=true;
            }
            if (!smokeFrames && (paused || controls || !emu.loaded() || credit<FrameSeconds)) SDL_Delay(1);
        }
        savePrefs();
        if (smokeFrames) {
            std::printf("Desktop smoke: rendered %u frames; ROM %s; %llu emulated dots.\n",rendered,
                emu.loaded() ? "loaded" : "not supplied",static_cast<unsigned long long>(emu.clockDots()));
            if (emu.loaded() && emu.clockDots()==0) return 5;
        }
        return 0;
    }
};
}

int main(int argc, char** argv) {
    App app;
    OptPath rom;
    for (int i=1;i<argc;++i) {
        const std::string_view flag(argv[i]);
        if (flag=="--help" || flag=="-h") {
            std::puts("Usage: gameboy-color [ROM.gb|ROM.gbc] [--smoke-frames N]");
            return 0;
        }
        if (flag=="--smoke-frames" && i+1<argc) {
            try {
                std::size_t p=0; const std::string val(argv[++i]); const auto n=std::stoul(val,&p);
                if (p!=val.size() || n==0 || n>10000) throw std::invalid_argument("frame count");
                app.smokeFrames=static_cast<unsigned>(n);
            }
            catch (...) { std::fputs("Invalid smoke frame count.\n",stderr); return 1; }
        } else if (!rom && !flag.starts_with('-')) rom=fs::path(argv[i]);
        else { std::fputs("Unexpected argument. See --help.\n",stderr); return 1; }
    }
    if (!app.init()) { std::fprintf(stderr,"Desktop initialization: %s\n",SDL_GetError()); return 2; }
    if (rom) {
        app.open(*rom);
        if (app.smokeFrames && !app.emu.loaded()) {
            std::fprintf(stderr,"ROM load: %s\n",app.problem.c_str());
            return 2;
        }
    }
    return app.loop();
}
