#include <Geode/Geode.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <random>
#include <set>
#include <tuple>

using namespace geode::prelude;

namespace {

// IDs de objetos del juego
constexpr int BLOCK = 1, SPIKE = 8;
constexpr int CUBE_PORTAL = 12, NORMAL_GRAVITY = 10;

using IdTable = std::vector<std::pair<std::string_view, int>>;
IdTable const MODES = {
    {"ship", 13}, {"ball", 47}, {"ufo", 111}, {"wave", 660},
    {"robot", 745}, {"spider", 1331}, {"swing", 1933}
};

// velocidades en bloques por segundo
struct Speed { std::string_view name; int id; double blocks; };
std::array<Speed, 5> const SPEEDS = {{
    {"0.5", 200, 8.372}, {"1", 201, 10.386}, {"2", 202, 12.914}, {"3", 203, 15.6}, {"4", 1334, 19.2}
}};

// salto del cubo (aproximado), en bloques y segundos
constexpr double JUMP = 19.5, GRAVITY = 90.8;
double airTime(int rise) {
    return (JUMP + std::sqrt(JUMP * JUMP - 2 * GRAVITY * rise)) / GRAVITY;
}

int lookup(IdTable const& table, std::string_view name) {
    for (auto const& [key, id] : table) {
        if (key == name) return id;
    }
    return 0;
}

std::string readString(matjson::Value const& v, std::string const& fallback) {
    return v.asString().unwrapOr(fallback);
}

int readInt(matjson::Value const& v, int fallback, int min, int max) {
    return std::clamp(static_cast<int>(v.asInt().unwrapOr(fallback)), min, max);
}

// objetos del ultimo layout, para poder borrarlo completo
std::vector<Ref<GameObject>> lastLayout;

struct Section {
    std::string mode, style, speed;
    int energy, bars;
    bool pads, orbs;
};

// Construye el layout siguiendo los pulsos de la cancion
class Builder {
    LevelEditorLayer* m_editor;
    std::mt19937 m_rng{std::random_device{}()};
    double m_beatTime;
    int m_hard; // -1 facil, 0 normal, 1 dificil
    // posicion (bloques) y tiempo del ultimo cambio de velocidad
    double m_originX = 0, m_originTime = 0, m_v = SPEEDS[1].blocks;
    int m_beat = 4;
    int m_padIndex = 0, m_orbIndex = 0, m_ceilingIndex = 0;

    int random(int min, int max) {
        return std::uniform_int_distribution<int>(min, std::max(min, max))(m_rng);
    }
    double timeOf(int beat) const { return beat * m_beatTime; }
    double xAt(double time) const { return m_originX + (time - m_originTime) * m_v; }
    double timeAt(double x) const { return m_originTime + (x - m_originX) / m_v; }
    int beatAfter(double x) const { return static_cast<int>(std::ceil(this->timeAt(x) / m_beatTime)); }

    // cada cuantos pulsos hay una accion para que se sienta comodo
    int interval(double seconds) const {
        return std::max(1, static_cast<int>(std::ceil(seconds / m_beatTime - 0.05)));
    }
    int actionInterval(int energy) const {
        return this->interval(energy <= 1 ? .9 : energy == 2 ? .7 : .62);
    }

    void put(int id, double x, double y, float rotation = 0.f) {
        // en el editor el suelo esta en y = 90
        auto obj = m_editor->createObject(
            id, {static_cast<float>(x * 30.0), static_cast<float>(90.0 + y)}, true
        );
        if (!obj) return;
        if (rotation != 0.f) obj->setRotation(rotation);
        lastLayout.emplace_back(obj);
        count++;
    }
    void cell(int id, double x, int row, float rotation = 0.f) {
        this->put(id, x, row * 30.0 + 15.0, rotation);
    }
    void platform(double from, double to, int height) {
        if (height <= 0 || to - from < 1) return;
        for (double x = from + .5; x < to - 1; x += 1) this->cell(BLOCK, x, height - 1);
        this->cell(BLOCK, to - .5, height - 1);
    }
    void floorSpikes(double from, double to) {
        for (double x = from; x <= to; x += 1) this->cell(SPIKE, x, 0);
    }

    void speed(std::string const& name) {
        for (auto const& speed : SPEEDS) {
            if (speed.name != name || speed.blocks == m_v) continue;
            double x = this->xAt(this->timeOf(m_beat));
            this->put(speed.id, x, 45);
            m_originTime = this->timeOf(m_beat);
            m_originX = x;
            m_v = speed.blocks;
            m_beat += this->interval(.5);
        }
    }

    // ---- cubo ----

    // saltos sobre el suelo: un motivo de 4 acciones que se repite
    void cubeGround(Section const& sec, int end, bool robot) {
        std::vector<std::string> pool = {"spike", "spike", "block"};
        if (sec.energy > 1) pool.push_back("double");
        if (!robot && sec.pads) { pool.push_back("pad"); pool.push_back("ceiling"); }
        if (!robot && sec.orbs && m_beatTime >= .28 && m_beatTime <= .42) pool.push_back("orb");
        if (sec.energy <= 1) pool.push_back("rest");

        std::array<std::string, 4> motif;
        for (auto& action : motif) action = pool[this->random(0, pool.size() - 1)];
        int step = this->actionInterval(sec.energy);
        if (robot) step = std::max(step, this->interval(.85));

        for (int i = 0; m_beat < end; i++) {
            auto action = motif[i % 4];
            // la ultima accion cambia en cada repeticion
            if (i % 4 == 3) action = pool[this->random(0, pool.size() - 1)];
            double t = this->timeOf(m_beat);
            double x = this->xAt(t);
            int next = m_beat + step;

            if (action == "spike" || action == "double") {
                int n = action == "double" && !robot ? (m_hard > 0 && m_v > 10 ? 3 : 2) : 1;
                double mid = x + m_v * (robot ? .17 : .215);
                for (int k = 0; k < n; k++) this->cell(SPIKE, mid + k - (n - 1) / 2.0, 0);
            }
            else if (action == "block") {
                double land = x + m_v * airTime(1);
                this->platform(land - .7, land + 1, 1);
            }
            else if (action == "pad") {
                static std::array<int, 3> const ids = {35, 140, 1332};
                static std::array<double, 3> const air = {.59, .34, .70};
                int k = m_padIndex++ % 3;
                this->put(ids[k], x, 2);
                this->floorSpikes(x + 2, x + (k == 1 ? 2 : m_v * air[k] - 2.5));
                next = m_beat + this->interval(air[k] + .3);
            }
            else if (action == "ceiling") {
                // pad azul, pad de arana y orbe azul
                int which = m_ceilingIndex++ % 3;
                next = m_beat + std::max(2 * step, this->interval(1.3));
                double stop = this->xAt(this->timeOf(next)) - m_v * .45;
                if (which == 2) this->put(84, x, 45);
                else this->put(which == 0 ? 67 : 3005, x, 2);
                for (double c = x - 2; c <= stop; c += 1) this->cell(BLOCK, c, 4);
                this->floorSpikes(x + 3, stop - 4);
                this->put(NORMAL_GRAVITY, stop, 75);
                next += 1;
            }
            else if (action == "orb") {
                static std::array<int, 3> const ids = {36, 141, 1333};
                int id = ids[m_orbIndex++ % 3];
                double height = JUMP * m_beatTime - GRAVITY * m_beatTime * m_beatTime / 2;
                this->put(id, x + m_v * m_beatTime, 15 + height * 30);
                this->floorSpikes(x + 2, x + m_v * (m_beatTime + .3));
                next = m_beat + this->interval(m_beatTime + .9);
            }
            m_beat = next;
        }
    }

    // saltos entre plataformas en el aire, un salto por pulso fuerte
    void cubeAir(Section const& sec, int end) {
        int step = this->actionInterval(sec.energy);
        std::array<int, 4> motif;
        for (auto& rise : motif) rise = this->random(-1, 1);

        int height = 0, last = 0;
        double platformStart = 0;
        for (int i = 0; m_beat < end; i++, m_beat += step) {
            double x = this->xAt(this->timeOf(m_beat));
            int rise = motif[i % 4];
            if (i % 4 == 3) rise = this->random(-2, 1);
            int target = std::clamp(height + rise, 1, 4);
            if (target == height) target = height >= 3 ? height - 1 : height + 1;
            target = std::min(target, height + 1);
            rise = target - height;
            if (rise < -2) { rise = -2; target = height - 2; }

            double takeoff = x + .5;
            this->platform(platformStart, takeoff, height);
            double land = x + m_v * airTime(rise);
            platformStart = land - .7;
            if (sec.energy > 1 && height > 0) this->floorSpikes(x + 1.5, platformStart - 1);
            height = target;
            last = m_beat;
        }
        // plataforma final y caida segura al suelo
        double x = this->xAt(this->timeOf(last));
        this->platform(platformStart, x + m_v * .6, height);
        m_beat = this->beatAfter(x + m_v * 1.0) + 1;
    }

    // ---- vehiculos ----

    // nave, ufo, wave y swing: el pasillo sube y baja en los pulsos
    void corridor(Section const& sec, int portal, int end) {
        constexpr int ROWS = 10;
        bool wave = sec.mode == "wave";
        int gap = std::clamp(8 - sec.energy - m_hard, 4, 7);
        int top = ROWS - gap - 1;
        int every = wave ? this->interval(.3)
            : this->interval(sec.energy <= 1 ? 1.4 : sec.energy == 2 ? .9 : .65);

        double start = this->xAt(this->timeOf(m_beat));
        this->put(portal, start, 45);

        double x = start + 2;
        auto column = [&](int low, int size) {
            for (int r = 0; r < low; r++) this->cell(BLOCK, x, r);
            for (int r = low + size; r < ROWS; r++) this->cell(BLOCK, x, r);
            x += 1;
        };

        m_beat = this->beatAfter(start + 5);
        double key = this->xAt(this->timeOf(m_beat));
        while (x < key) column(0, gap);

        int low = 0;
        bool up = true;
        for (; m_beat < end; m_beat += every) {
            double nextKey = this->xAt(this->timeOf(m_beat + every));
            int length = std::max(1, static_cast<int>(std::lround(nextKey - x)));
            // la wave va a 45 grados; los demas suben mas suave
            int reach = std::min(top, wave ? length : std::max(1, length / 2));
            if (low >= top) up = false;
            if (low <= 0) up = true;
            int amount = wave ? reach : this->random(std::max(1, reach / 2), reach);
            int target = std::clamp(low + (up ? amount : -amount), 0, top);
            up = !up;

            int from = low;
            int change = target - from;
            for (int i = 1; i <= length; i++) {
                int slope = wave ? i : (std::abs(change) * i + length - 1) / length;
                low = from + (change > 0 ? 1 : -1) * std::min(std::abs(change), slope);
                column(low, gap);
            }
        }
        while (low > 0) {
            low--;
            column(low, gap);
            column(low, gap);
        }
        for (int i = 0; i < 3; i++) column(0, 3);
        this->put(CUBE_PORTAL, x, 45);
        m_beat = this->beatAfter(x + 2) + 1;
    }

    // bola y arana: cambiar de superficie en cada pulso fuerte
    void surfaces(Section const& sec, int portal, int end) {
        bool spider = sec.mode == "spider";
        int step = this->interval(sec.energy <= 1 ? 1.0 : sec.energy == 2 ? .75 : .6);
        double start = this->xAt(this->timeOf(m_beat));
        this->put(portal, start, 45);
        m_beat = this->beatAfter(start + 5);

        bool ceiling = false;
        for (; m_beat < end; m_beat += step) {
            double x = this->xAt(this->timeOf(m_beat));
            // el pico queda en la superficie que acabas de dejar
            double hazard = x + (spider ? 1.5 : 2.5);
            int width = sec.energy > 1 ? this->random(1, 2) : 1;
            for (int i = 0; i < width; i++) {
                this->cell(SPIKE, hazard + i, ceiling ? 5 : 0, ceiling ? 180.f : 0.f);
            }
            ceiling = !ceiling;
        }
        double stop = this->xAt(this->timeOf(m_beat));
        for (double x = start + 2; x < stop; x += 1) this->cell(BLOCK, x, 6);
        for (double y : {45.0, 135.0}) {
            this->put(NORMAL_GRAVITY, stop, y);
            this->put(CUBE_PORTAL, stop + 1, y);
        }
        m_beat = this->beatAfter(stop + 5) + 1;
    }

public:
    int count = 0;

    Builder(LevelEditorLayer* editor, double bpm, std::string const& difficulty)
        : m_editor(editor), m_beatTime(60.0 / bpm),
          m_hard(difficulty == "easy" ? -1 : difficulty == "hard" ? 1 : 0) {
        double maxX = 0;
        for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
            maxX = std::max(maxX, static_cast<double>(obj->getPositionX()) / 30.0);
        }
        if (maxX > 0) {
            // continuar despues de lo que ya existe
            double x = maxX + 6;
            this->put(CUBE_PORTAL, x, 45);
            this->put(NORMAL_GRAVITY, x + 1, 45);
            this->put(SPEEDS[1].id, x + 2, 45);
            m_beat = this->beatAfter(x + 4);
        }
    }

    void build(Section const& sec) {
        this->speed(sec.speed);
        int end = m_beat + sec.bars * 4;

        if (sec.mode == "ball" || sec.mode == "spider") {
            this->surfaces(sec, lookup(MODES, sec.mode), end);
        }
        else if (sec.mode == "robot") {
            this->put(lookup(MODES, "robot"), this->xAt(this->timeOf(m_beat)), 45);
            m_beat += this->interval(.5);
            this->cubeGround(sec, end, true);
            this->put(CUBE_PORTAL, this->xAt(this->timeOf(m_beat)), 45);
            m_beat += this->interval(.5);
        }
        else if (int portal = lookup(MODES, sec.mode)) {
            this->corridor(sec, portal, end);
        }
        else if (sec.style == "air") this->cubeAir(sec, end);
        else if (sec.style == "mix") {
            this->cubeGround(sec, m_beat + sec.bars * 2, false);
            this->cubeAir(sec, end);
        }
        else this->cubeGround(sec, end, false);
    }
};

int buildLayout(LevelEditorLayer* editor, matjson::Value const& plan, std::string const& difficulty,
                int bpm, int energy) {
    lastLayout.clear();
    Builder b(editor, bpm, difficulty);
    int used = 0;
    for (auto const& item : plan["sections"]) {
        if (++used > 30 || b.count > 6000) break;
        Section sec;
        sec.mode = readString(item["mode"], "cube");
        sec.style = readString(item["style"], "mix");
        sec.energy = readInt(item["energy"], energy, 1, 3);
        sec.bars = readInt(item["bars"], 4, 1, 8);
        sec.speed = readString(item["speed"], sec.energy == 3 ? (difficulty == "hard" ? "3" : "2") : "1");
        sec.pads = item["pads"].asBool().unwrapOr(true);
        sec.orbs = item["orbs"].asBool().unwrapOr(true);
        b.build(sec);
    }
    return b.count;
}

// estructura de cancion: intro, subida, drop, descanso, drop, final
matjson::Value randomPlan(int energy) {
    static std::mt19937 rng(std::random_device{}());
    std::vector<std::string> modes;
    for (auto const& [name, id] : MODES) modes.emplace_back(name);
    std::shuffle(modes.begin(), modes.end(), rng);

    auto sections = matjson::Value::array();
    auto add = [&](std::string const& mode, std::string const& style, int change, int bars) {
        auto sec = matjson::Value::object();
        sec["mode"] = mode;
        sec["style"] = style;
        sec["energy"] = std::clamp(energy + change, 1, 3);
        sec["bars"] = bars;
        sections.push(sec);
    };
    add("cube", "ground", -1, 4);
    add("cube", "air", 0, 4);
    add(modes[0], "", 1, 4);
    add("cube", "mix", -1, 4);
    add(modes[1], "", 0, 3);
    add("cube", "air", 1, 4);
    add(modes[2], "", 1, 4);
    add("cube", "ground", -1, 2);

    auto plan = matjson::Value::object();
    plan["sections"] = sections;
    return plan;
}

char const* SYSTEM_PROMPT = R"(You design the structure of a rhythm-synced Geometry Dash layout.
The mod places the objects on the beat; you choose the sections.
THE PLAYER'S REQUEST COMES FIRST: obey it exactly, and never add a vehicle, pad, orb or speed they excluded.
The player usually writes in Spanish (nave=ship, bola=ball, arana=spider, onda=wave, en el aire=air).

Answer only with JSON: {"summary":"one short Spanish sentence","sections":[...]}
Each section: {"mode":"cube|ship|ball|ufo|wave|robot|spider|swing",
"style":"ground|air|mix" (cube only; air = jumping between floating platforms),
"energy":1-3 (1 calm, 3 wild), "bars":1-8 (4 beats each),
"speed":"0.5"|"1"|"2"|"3"|"4" (optional), "pads":bool, "orbs":bool}

Match the song: calm songs (like Stereo Madness) use energy 1-2, speed 1, mostly cube, long sections.
Wild songs (like Skrillex dubstep) use calm intros, then drops with energy 3, speed 2-3, wave/ship/ball,
shorter sections. Structure it like a song: intro, build, drop, break, second drop, outro.
Balance: never more than two hard sections in a row; use air cube often. 6-16 sections total.)";

std::string makePrompt(std::string const& request, std::string const& difficulty, int bpm, int energy) {
    static std::mt19937 rng(std::random_device{}());
    return fmt::format(
        "Request: {}\nBPM: {}\nSong energy chosen: {} of 3\nDifficulty: {}\nVariation seed: {}",
        request, bpm, energy, difficulty, rng()
    );
}

class AutoLayoutPopup : public Popup {
    Ref<LevelEditorLayer> m_editor;
    TextInput* m_input = nullptr;
    CCLabelBMFont* m_status = nullptr;
    async::TaskHolder<web::WebResponse> m_request;
    bool m_busy = false;
    ButtonSprite* m_difficultyLabel = nullptr;
    ButtonSprite* m_energyLabel = nullptr;
    TextInput* m_bpm = nullptr;
    std::vector<std::chrono::steady_clock::time_point> m_taps;
    std::vector<std::string> m_models;
    size_t m_attempt = 0;
    std::string m_prompt;

    bool setup(LevelEditorLayer* editor) {
        if (!Popup::init(360.f, 280.f)) return false;
        m_editor = editor;
        this->setTitle("AutoLayout IA");

        m_input = TextInput::create(300.f, "Cancion y que quieres");
        m_input->setCommonFilter(CommonFilter::Any);
        m_input->setMaxCharCount(300);
        m_mainLayer->addChildAtPosition(m_input, Anchor::Center, {0.f, 65.f});

        auto label = CCLabelBMFont::create("BPM:", "goldFont.fnt");
        label->setScale(.6f);
        m_mainLayer->addChildAtPosition(label, Anchor::Center, {-105.f, 25.f});
        m_bpm = TextInput::create(70.f, "BPM");
        m_bpm->setCommonFilter(CommonFilter::Uint);
        m_bpm->setMaxCharCount(3);
        m_bpm->setString(std::to_string(Mod::get()->getSavedValue<int>("bpm", 160)));
        m_mainLayer->addChildAtPosition(m_bpm, Anchor::Center, {-45.f, 25.f});
        this->addButton("Toca al ritmo", 75.f, 165.f, menu_selector(AutoLayoutPopup::onTap));
        m_energyLabel = this->addButton(
            energyName(), 0.f, 100.f, menu_selector(AutoLayoutPopup::onEnergy)
        );

        m_status = CCLabelBMFont::create("", "bigFont.fnt");
        m_status->setScale(.35f);
        m_mainLayer->addChildAtPosition(m_status, Anchor::Center, {0.f, -12.f});

        this->addButton("Con IA", -110.f, 65.f, menu_selector(AutoLayoutPopup::onAI));
        this->addButton("Aleatorio", 0.f, 65.f, menu_selector(AutoLayoutPopup::onRandom));
        this->addButton("Clave", 110.f, 65.f, menu_selector(AutoLayoutPopup::onSettings));
        m_difficultyLabel = this->addButton(
            difficultyName(), -75.f, 30.f, menu_selector(AutoLayoutPopup::onDifficulty)
        );
        this->addButton("Borrar ultimo", 75.f, 30.f, menu_selector(AutoLayoutPopup::onDelete));
        return true;
    }

    ButtonSprite* addButton(char const* text, float x, float y, SEL_MenuHandler handler) {
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(.7f);
        auto button = CCMenuItemSpriteExtra::create(sprite, this, handler);
        m_buttonMenu->addChildAtPosition(button, Anchor::Bottom, {x, y});
        return sprite;
    }

    static int energy() {
        return Mod::get()->getSavedValue<int>("energy", 2);
    }

    static char const* energyName() {
        int value = energy();
        return value == 1 ? "Cancion calmada" : value == 3 ? "Cancion alocada" : "Cancion normal";
    }

    void onEnergy(CCObject*) {
        if (m_busy) return;
        Mod::get()->setSavedValue("energy", energy() % 3 + 1);
        m_energyLabel->setString(energyName());
    }

    // el BPM escrito, limitado a valores razonables
    int bpm() {
        int value = utils::numFromString<int>(m_bpm->getString()).unwrapOr(160);
        value = std::clamp(value, 60, 240);
        Mod::get()->setSavedValue("bpm", value);
        return value;
    }

    // calcula el BPM con los toques del jugador
    void onTap(CCObject*) {
        auto now = std::chrono::steady_clock::now();
        if (!m_taps.empty() && now - m_taps.back() > std::chrono::seconds(2)) m_taps.clear();
        m_taps.push_back(now);
        if (m_taps.size() < 4) return this->status("Sigue tocando al ritmo...");
        double seconds = std::chrono::duration<double>(m_taps.back() - m_taps.front()).count();
        int value = static_cast<int>(std::lround(60.0 * (m_taps.size() - 1) / seconds));
        m_bpm->setString(std::to_string(value));
        this->status(fmt::format("BPM detectado: {}", value));
    }

    static std::string difficulty() {
        return Mod::get()->getSavedValue<std::string>("difficulty", "normal");
    }

    static char const* difficultyName() {
        auto value = difficulty();
        return value == "easy" ? "Facil" : value == "hard" ? "Dificil" : "Normal";
    }

    void onDifficulty(CCObject*) {
        if (m_busy) return;
        auto value = difficulty();
        std::string next = value == "easy" ? "normal" : value == "normal" ? "hard" : "easy";
        Mod::get()->setSavedValue("difficulty", next);
        m_difficultyLabel->setString(difficultyName());
    }

    void onDelete(CCObject*) {
        if (m_busy) return;
        m_editor->m_editorUI->deselectAll();
        int removed = 0;
        for (auto const& obj : lastLayout) {
            // solo lo que sigue en este nivel
            if (!m_editor->m_objects->containsObject(obj.data())) continue;
            m_editor->removeObject(obj.data(), true);
            removed++;
        }
        lastLayout.clear();
        this->status(removed ? fmt::format("Borrados {} objetos", removed) : "No hay layout que borrar");
    }

    void status(std::string const& text) {
        m_status->setString(text.c_str());
        m_status->limitLabelWidth(320.f, .35f, .1f);
    }

    void finish(matjson::Value const& plan) {
        int count = buildLayout(m_editor, plan, difficulty(), this->bpm(), energy());
        Notification::create(fmt::format("Layout listo: {} objetos", count), NotificationIcon::Success)->show();
        auto summary = readString(plan["summary"], "");
        this->onClose(nullptr);
        if (!summary.empty()) {
            FLAlertLayer::create("La IA hizo", summary.substr(0, 250), "OK")->show();
        }
    }

    void onSettings(CCObject*) {
        openSettingsPopup(Mod::get());
    }

    void onRandom(CCObject*) {
        if (m_busy) return;
        this->finish(randomPlan(energy()));
    }

    static std::string trim(std::string text) {
        std::erase_if(text, [](unsigned char c) { return std::isspace(c) || c == '"'; });
        return text;
    }

    void onAI(CCObject*) {
        if (m_busy) return;
        if (trim(Mod::get()->getSettingValue<std::string>("api-key")).empty()) {
            return this->status("Primero pon tu API key (boton Clave)");
        }
        if (m_input->getString().empty()) return this->status("Escribe que layout quieres");

        // el modelo elegido y despues los de respaldo
        m_models = {trim(Mod::get()->getSettingValue<std::string>("model"))};
        for (auto name : {"gemini-3.8-flash", "gemini-3.6-flash", "gemini-3.5-flash-lite"}) {
            if (m_models.front() != name) m_models.emplace_back(name);
        }
        m_attempt = 0;
        m_prompt = makePrompt(m_input->getString(), difficulty(), this->bpm(), energy());
        m_busy = true;
        this->send();
    }

    void send() {
        auto part = matjson::Value::object();
        part["text"] = m_prompt;
        auto parts = matjson::Value::array();
        parts.push(part);
        auto content = matjson::Value::object();
        content["parts"] = parts;
        auto contents = matjson::Value::array();
        contents.push(content);
        auto config = matjson::Value::object();
        config["responseMimeType"] = "application/json";
        auto rules = matjson::Value::object();
        rules["text"] = SYSTEM_PROMPT;
        auto rulesParts = matjson::Value::array();
        rulesParts.push(rules);
        auto system = matjson::Value::object();
        system["parts"] = rulesParts;
        auto body = matjson::Value::object();
        body["systemInstruction"] = system;
        body["contents"] = contents;
        body["generationConfig"] = config;

        auto request = web::WebRequest();
        request.header("x-goog-api-key", trim(Mod::get()->getSettingValue<std::string>("api-key")));
        request.bodyJSON(body);
        request.timeout(asp::Duration::fromSecs(120));

        auto const& model = m_models[m_attempt];
        this->status(fmt::format("Pensando con {}... (puede tardar 1 minuto)", model));
        m_request.spawn(
            request.post(fmt::format(
                "https://generativelanguage.googleapis.com/v1beta/models/{}:generateContent", model
            )),
            [this](web::WebResponse response) { this->onResponse(response); }
        );
    }

    // prueba el siguiente modelo; si ya no hay, muestra el error completo
    void fail(std::string const& reason, bool retry) {
        log::warn("IA ({}): {}", m_models[m_attempt], reason);
        if (retry && m_attempt + 1 < m_models.size()) {
            m_attempt++;
            return this->send();
        }
        m_busy = false;
        this->status("No se pudo generar");
        FLAlertLayer::create("Error de la IA", reason.substr(0, 300), "OK")->show();
    }

    void onResponse(web::WebResponse const& response) {
        auto json = response.json().unwrapOr(matjson::Value());
        if (!response.ok()) {
            auto message = readString(json["error"]["message"], "Sin conexion o sin respuesta");
            int code = response.code();
            // 400 y 403 suelen ser la clave; cambiar de modelo no ayuda
            return this->fail(fmt::format("Codigo {}: {}", code, message), code != 400 && code != 403);
        }

        std::string text;
        for (auto const& part : json["candidates"][0]["content"]["parts"]) {
            if (!part["thought"].asBool().unwrapOr(false)) text += readString(part["text"], "");
        }
        auto begin = text.find('{');
        auto end = text.rfind('}');
        if (begin == std::string::npos || end == std::string::npos || end < begin) {
            return this->fail("La IA no devolvio un layout", true);
        }
        auto plan = matjson::parse(text.substr(begin, end - begin + 1));
        if (plan.isErr()) return this->fail("La respuesta de la IA llego incompleta", true);
        auto value = plan.unwrap();
        if (!value["sections"].isArray() || value["sections"].size() == 0) {
            return this->fail("La IA no devolvio obstaculos", true);
        }
        m_busy = false;
        this->finish(value);
    }

public:
    static AutoLayoutPopup* create(LevelEditorLayer* editor) {
        auto popup = new AutoLayoutPopup();
        if (popup->setup(editor)) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

} // namespace

class $modify(AutoLayoutPauseLayer, EditorPauseLayer) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorPauseLayer::init(editor)) return false;

        auto sprite = ButtonSprite::create("Layout IA");
        sprite->setScale(.6f);
        auto button = CCMenuItemSpriteExtra::create(
            sprite, this, menu_selector(AutoLayoutPauseLayer::onAutoLayout)
        );
        auto menu = CCMenu::create();
        menu->setID("autolayout-menu"_spr);
        auto size = CCDirector::get()->getWinSize();
        menu->setPosition({size.width / 2.f, size.height - 20.f});
        menu->addChild(button);
        this->addChild(menu, 10);
        return true;
    }

    void onAutoLayout(CCObject*) {
        AutoLayoutPopup::create(m_editorLayer)->show();
    }
};
