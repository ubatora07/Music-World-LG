#include "player.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace mw {
namespace {
void check(bool ok) {
    if (!ok)
        throw std::runtime_error(SDL_GetError());
}
constexpr int W = 240, H = 400;
constexpr uint32_t scene = 0x17064C8, phase = 0x17064CC, songTime = 0x173CD38;
constexpr uint64_t ms = 1000000;
void disc(SDL_Renderer* r, int cx, int cy, int radius) {
    for (int y = -radius; y <= radius; ++y) {
        const int x = static_cast<int>(std::sqrt(radius * radius - y * y));
        SDL_RenderLine(r, float(cx - x), float(cy + y), float(cx + x), float(cy + y));
    }
}
} // namespace

Runtime::Runtime() {
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
    SDL_SetHint(SDL_HINT_ANDROID_LOW_LATENCY_AUDIO, "1");
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "1");
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "Portrait");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    // SDL reports native touch separately from the mouse. Do not synthesize a
    // second click for the same gesture, especially for rapid triple taps.
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    check(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS));
    SDL_InitSubSystem(SDL_INIT_AUDIO); // Play silently if no output device exists.
}
Runtime::~Runtime() {
    SDL_Quit();
}

bool SDLCALL Player::onEvent(void* context, SDL_Event* ev) {
    if (ev->type == SDL_EVENT_WILL_ENTER_BACKGROUND || ev->type == SDL_EVENT_DID_ENTER_BACKGROUND) {
        auto* player = static_cast<Player*>(context);
        player->background.store(true);
        player->audio.freeze(true);
    }
    return true;
}
Player::Player(const Assets& data, Storage& disk, bool hidden) : assets(data), store(disk) {
    for (int i = 1; i <= 22; ++i)
        audio.load(i, assets[i]);
    audio.setVolume(store.prefs.gain, store.prefs.mute);
    SDL_Rect bounds{0, 0, 1280, 900};
    SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &bounds);
    int w = bounds.h >= 840 ? 480 : (bounds.h >= 690 ? 390 : 300);
    auto flags = SDL_WINDOW_FULLSCREEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    win.reset(SDL_CreateWindow("Music World LG", w, w * 5 / 3, flags));
    check(bool(win));
    SDL_DisableScreenSaver();
    renderer.reset(SDL_CreateRenderer(win.get(), nullptr));
    check(bool(renderer));
    SDL_SetRenderDrawBlendMode(renderer.get(), SDL_BLENDMODE_BLEND);
    texture.reset(
        SDL_CreateTexture(renderer.get(), SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, W, H));
    check(bool(texture));
    check(SDL_SetTextureScaleMode(texture.get(), SDL_SCALEMODE_NEAREST));
    layout();
    start();
    draw();
    if (!hidden)
        check(SDL_ShowWindow(win.get()));
    check(SDL_AddEventWatch(onEvent, this));
    next = SDL_GetTicksNS() + guest->timestep() * ms;
}

Player::~Player() {
    SDL_RemoveEventWatch(onEvent, this);
    audio.stop();
}

void Player::start() {
    audio.stop();
    held = byTouch = frozen = false;
    lastVideo = ~uint64_t(0);
    dirty = true;
    guest.reset();
    guest = std::make_unique<Machine>(
        assets[0], store.prefs.ru ? assets[23] : Blob{}, store.profile,
        [this](Blob bytes) { saveError = !store.save(bytes); },
        [this](auto... args) { return audio.command(args...); });
    guest->boot();
    next = SDL_GetTicksNS() + guest->timestep() * ms;
    title();
}

void Player::title(const std::string& info) {
    std::string text = info;
    until = text.empty() ? 0 : SDL_GetTicksNS() + 2000 * ms;
    if (text.empty())
        text = store.prefs.ru ? "RU" : "EN";
    if (!audio.enabled())
        text = "Нет звукового устройства";
    if (store.prefs.mute)
        text = "Без звука   ·   M";
    if (frozen)
        text = "Пауза   ·   Пробел";
    if (saveError)
        text = "Ошибка сохранения";
    SDL_SetWindowTitle(win.get(), ("Music World   •   LG     |     " + text).c_str());
}
void Player::layout() {
    int w = 0, h = 0;
    SDL_GetRenderOutputSize(renderer.get(), &w, &h);
    // Preserve the LG picture and its touch map, including after Android insets change.
    if(w<=0 || h<=0) return;
    margin = std::clamp((h*W/w - H)/2,0,80);
    check(SDL_SetRenderLogicalPresentation(renderer.get(), W, H+2*margin, SDL_LOGICAL_PRESENTATION_LETTERBOX));
    dirty = true;
}
bool Player::playing() const {
    return guest->rd(scene) == 10 && guest->rd(phase) == 1;
}
void Player::togglePause() {
    release();
    frozen = !frozen;
    audio.freeze(frozen);
    if (!frozen)
        next = SDL_GetTicksNS() + guest->timestep() * ms;
    dirty = true;
    title();
}

void Player::draw() {
    auto* r = renderer.get();
    if (lastVideo != guest->video()) {
        guest->readLCD(lcd);
        check(SDL_UpdateTexture(texture.get(), nullptr, lcd.data(), W * 2));
        lastVideo = guest->video();
    }
    SDL_SetRenderDrawColor(r, 10, 8, 20, 255);
    check(SDL_RenderClear(r));
    const SDL_FRect target{0,float(margin),W,H};
    check(SDL_RenderTexture(r, texture.get(), nullptr, &target));
    if (frozen) {
        SDL_SetRenderDrawColor(r, 12, 4, 41, 125);
        SDL_RenderFillRect(r, &target);
        SDL_SetRenderDrawColor(r, 249, 246, 255, 255);
        disc(r, 120, margin+200, 22);
        SDL_SetRenderDrawColor(r, 99, 36, 194, 255);
        disc(r, 120, margin+200, 20);
        SDL_SetRenderDrawColor(r, 255, 255, 255, 255);
        for(int i=-10;i<=10;++i){
            const SDL_FRect row{114,float(200+margin+i),float(17-std::abs(i)*1.55),1};
            SDL_RenderFillRect(r,&row);
        }
    }
    if(margin>=32)controls();
    check(SDL_RenderPresent(r));
    ++renders;
    dirty = false;
}

void Player::controls() {
    auto* r=renderer.get();
    const int cy=H+margin+margin/2-2;
    auto box=[&](float x,float y,float w,float h) {
        const SDL_FRect rect{x,float(cy)+y,w,h};
        SDL_RenderFillRect(r,&rect);
    };
    bool language=guest->rd(scene)<=2;
    for(int x:{60,120,180}){
        SDL_SetRenderDrawColor(r, x==120 ? 87:35, x==120 ? 53:30, x==120 ? 157:55, 255);
        disc(r,x,cy,14);
    }
    // Lettering stays deliberately pixel-aligned like the original LG controls.
    static const uint8_t R[]={30,17,17,30,20,18,17}, U[]={17,17,17,17,17,17,14};
    static const uint8_t E[]={31,16,16,30,16,16,31}, N[]={17,25,25,21,19,19,17};
    SDL_SetRenderDrawColor(r,language ? 233:119,language ? 224:107,language ? 255:148,255);
    auto glyph=[&](int x,const uint8_t* rows){
        for(int j=0;j<7;j++)for(int i=0;i<5;i++)
            if(rows[j]&(16>>i))box(float(x+i),float(j-3),1,1);
    };
    glyph(54,store.prefs.ru ? R:E);
    glyph(61,store.prefs.ru ? U:N);
    SDL_SetRenderDrawColor(r,251,247,255,255);
    if(!frozen){box(115,-5,3,10);box(122,-5,3,10);}
    else for(int i=-5;i<=5;++i)box(117,float(i),float(10-std::abs(i)*1.7f),1);
    box(173,-2,4,5);
    for(int i=0;i<5;i++)box(float(176+i),float(-2-i),1,float(5+2*i));
    if(store.prefs.mute || !audio.enabled()){
        SDL_SetRenderDrawColor(r,255,141,156,255);
        for(int i=0;i<5;i++) {box(183+i,i-2,1,1);box(183+i,2-i,1,1);}
    } else for(int i=-4;i<=4;i++){
        box(186-std::abs(i)/2,float(i),1,1);
        if(std::abs(i)<3)box(183-std::abs(i)/2,float(i),1,1);
    }
}
void Player::release() {
    if (held)
        guest->touch(lastX, lastY, 1);
    held = false;
    byTouch = false;
}
void Player::pointer(float x, float y, int state) {
    if (!std::isfinite(x) || !std::isfinite(y))
        return;
    y -= float(margin);
    if (state==0 && margin>=32 && y>=H && std::abs(y-H-margin/2+2)<=19.f) {
        if (std::abs(x-60)<=23 && guest->rd(scene)<=2) key(SDL_SCANCODE_F2);
        else if (std::abs(x-120)<=23) togglePause();
        else if (std::abs(x-180)<=23) key(SDL_SCANCODE_M);
        dirty=true;
        return;
    }
    int px = int(std::clamp(x, 0.f, 239.f)), py = int(std::clamp(y, 0.f, 399.f));
    if (state == 0) {
        if (frozen) {
            togglePause();
            return;
        }
        if (x < 0 || x >= W || y < 0 || y >= H || held)
            return;
        lastX = px;
        lastY = py;
        held = true;
        guest->touch(px, py, 0);
    } else if (held) {
        if (px != lastX || py != lastY) {
            lastX = px;
            lastY = py;
            guest->touch(px, py, 2);
        }
        if (state == 1)
            release();
    }
}
void Player::key(SDL_Scancode code) {
    auto& prefs = store.prefs;
    if (code == SDL_SCANCODE_SPACE || code == SDL_SCANCODE_ESCAPE || code == SDL_SCANCODE_P ||
        code == SDL_SCANCODE_AC_BACK) {
        togglePause();
    } else if (code == SDL_SCANCODE_F12) {
        guest->readLCD(lcd);
        title(store.screenshot(lcd) ? "Снимок сохранён" : "Не удалось сохранить снимок");
    } else if (code == SDL_SCANCODE_F2) {
        if (guest->rd(scene) <= 2) {
            prefs.ru = !prefs.ru;
            if (!store.preferences())
                saveError = true;
            start();
        } else
            title("Для смены языка вернитесь в главное меню");
    } else if (code == SDL_SCANCODE_M || code == SDL_SCANCODE_MINUS || code == SDL_SCANCODE_EQUALS ||
               code == SDL_SCANCODE_KP_MINUS || code == SDL_SCANCODE_KP_PLUS) {
        if (code == SDL_SCANCODE_M)
            prefs.mute = !prefs.mute;
        else {
            prefs.mute = false;
            const int delta = (code == SDL_SCANCODE_MINUS || code == SDL_SCANCODE_KP_MINUS) ? -5 : 5;
            prefs.gain = std::clamp((std::round(prefs.gain * 100) + delta) / 100.f, 0.f, 1.f);
        }
        audio.setVolume(prefs.gain, prefs.mute);
        if (!store.preferences())
            saveError = true;
        title("Громкость  " + std::to_string(std::lround(100 * prefs.gain)) + "%");
    }
}

void Player::event(SDL_Event& e) {
    switch (e.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        done = true;
        break;
    case SDL_EVENT_KEY_DOWN:
        if (!e.key.repeat)
            key(e.key.scancode);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (!byTouch && e.button.which != SDL_TOUCH_MOUSEID && e.button.button == SDL_BUTTON_LEFT &&
            SDL_ConvertEventToRenderCoordinates(renderer.get(), &e))
            pointer(e.button.x, e.button.y, e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 0 : 1);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (held && !byTouch && e.motion.which != SDL_TOUCH_MOUSEID &&
            SDL_ConvertEventToRenderCoordinates(renderer.get(), &e))
            pointer(e.motion.x, e.motion.y, 2);
        break;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_MOTION:
        if (!SDL_ConvertEventToRenderCoordinates(renderer.get(), &e))
            break;
        if (e.type == SDL_EVENT_FINGER_DOWN && !held) {
            pointer(e.tfinger.x, e.tfinger.y, 0);
            if (held) {
                byTouch = true;
                finger = e.tfinger.fingerID;
            }
        } else if (byTouch && finger == e.tfinger.fingerID)
            pointer(e.tfinger.x, e.tfinger.y, e.type == SDL_EVENT_FINGER_UP ? 1 : 2);
        break;
    case SDL_EVENT_FINGER_CANCELED:
        if (byTouch && finger == e.tfinger.fingerID)
            release();
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        release();
        if (!frozen && playing())
            togglePause();
        break;
    case SDL_EVENT_WINDOW_MINIMIZED:
        if (!frozen)
            togglePause();
        break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        // SDL can regain focus before SurfaceFlinger accepts the first buffer
        // for a recreated SurfaceView. A paused game has no animation ticks.
        refreshAfter = SDL_GetTicksNS() + 100 * ms;
        refreshUntil = refreshAfter + 650 * ms;
        layout();
        lastVideo = ~uint64_t(0);
        break;
    case SDL_EVENT_RENDER_TARGETS_RESET:
    case SDL_EVENT_RENDER_DEVICE_RESET:
        lastVideo = ~uint64_t(0);
        dirty = true;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_EXPOSED:
        layout();
        break;
    }
}
bool Player::step() {
    SDL_Event e{};
    while (SDL_PollEvent(&e)) {
        event(e);
        if (done || guest->exiting())
            return false;
    }
    if (background.exchange(false) && !frozen)
        togglePause();
    auto now = SDL_GetTicksNS();
    if (until && now >= until)
        title();
    if (frozen && (refreshAfter==0 || now>=refreshAfter)) {
        lastVideo = ~uint64_t(0);
        dirty = true;
        refreshAfter = now + (now < refreshUntil ? 125 : 1200) * ms;
    }
    if (!frozen && now >= next) {
        if (now - next > 240 * ms) {
            ++stalls;
            // Preserve the next sample even if the renderer was interrupted.
            next = now;
        }
        // Phase-lock to the preceding deadline, not the end of rendering.
        // Menu transitions may request 10 ms ticks. Gameplay requests 50 ms.
        guest->frame();
        int delay = guest->timestep();
        if (delay == 50 && playing()) {
            // Android uses the same fixed-pitch audio path as the desktop.
            // Only trim a display deadline if the song clock drifts outside
            // the normal buffer jitter. One LG update still advances by 50 ms.
            const int track = audio.track();
            const int songMs = int(guest->rd(songTime)) * 10;
            if (track >= 2 && track <= 11 && songMs >= 250 && songMs < 120000) {
                const int pos = audio.positionMs();
                if (pos > 0) {
                    const int late = int(std::min<uint64_t>(240, (SDL_GetTicksNS() - next) / ms));
                    const int delta = (songMs - 25 + late) - pos;
                    const int drift = delta - std::clamp(delta, -20, 20);
                    delay += std::clamp(drift / 3, -12, 12);
                }
            }
        }
        next += uint64_t(delay) * ms;
        if (guest->exiting())
            return false;
        if (saveError)
            title();
    }
    if (dirty || lastVideo != guest->video())
        draw();
    now = SDL_GetTicksNS();
    if (frozen)
        SDL_Delay(10);
    else if (next > now + ms)
        SDL_Delay(static_cast<uint32_t>(std::min<uint64_t>(4, (next - now) / ms)));
    else if (next > now) SDL_DelayPrecise(next-now);
    return true;
}
} // namespace mw
