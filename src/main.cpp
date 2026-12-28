#include <Geode/Geode.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>

#include <algorithm>
#include <array>
#include <cctype>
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
IdTable const PADS = {{"yellow", 35}, {"pink", 140}, {"red", 1332}, {"blue", 67}, {"spider", 3005}};
IdTable const ORBS = {
    {"yellow", 36}, {"pink", 141}, {"red", 1333}, {"blue", 84},
    {"black", 1330}, {"dash", 1704}, {"spider", 3004}
};

struct Speed { std::string_view name; int id; float factor; };
std::array<Speed, 5> const SPEEDS = {{
    {"0.5", 200, .81f}, {"1", 201, 1.f}, {"2", 202, 1.24f}, {"3", 203, 1.5f}, {"4", 1334, 1.85f}
}};

int lookup(IdTable const& table, std::string_view name) {
    for (auto const& [key, id] : table) {
        if (key == name) return id;
    }
    return 0;
}

struct Difficulty {
    int maxSpikes;
    int rest; // bloques libres entre obstaculos
    int gap;  // alto de los pasillos de vuelo
};

Difficulty difficultyFrom(std::string const& name) {
    if (name == "easy") return {1, 7, 6};
    if (name == "hard") return {3, 4, 4};
    return {2, 5, 5};
}

std::string readString(matjson::Value const& v, std::string const& fallback) {
    return v.asString().unwrapOr(fallback);
}

int readInt(matjson::Value const& v, int fallback, int min, int max) {
    return std::clamp(static_cast<int>(v.asInt().unwrapOr(fallback)), min, max);
}

std::vector<Ref<GameObject>> lastLayout;

// Construye el layout por columnas (1 columna = 1 bloque = 30 unidades)
class Builder {
    LevelEditorLayer* m_editor;
    float m_startX = 0.f;
    float m_speed = 1.f;
    int m_col = 0;
    Difficulty m_diff;
    std::mt19937 m_rng{std::random_device{}()};

    void put(int id, int col, float y, float rotation = 0.f) {
        // en el editor el suelo esta en y = 90
        auto obj = m_editor->createObject(id, {m_startX + col * 30.f + 15.f, 90.f + y}, true);
        if (!obj) return;
        lastLayout.emplace_back(obj);
        if (rotation != 0.f) obj->setRotation(rotation);
        count++;
    }
    void cell(int id, int col, int row, float rotation = 0.f) {
        this->put(id, col, row * 30.f + 15.f, rotation);
    }
    // distancia ajustada a la velocidad actual
    int scaled(int blocks) const {
        return std::max(1, static_cast<int>(std::lround(blocks * m_speed)));
    }
    void floorSpikes(int from, int to) {
        for (int i = from; i <= to; i++) this->cell(SPIKE, m_col + i, 0);
    }

public:
    int count = 0;

    int random(int min, int max) {
        return std::uniform_int_distribution<int>(min, std::max(min, max))(m_rng);
    }

    Builder(LevelEditorLayer* editor, Difficulty diff) : m_editor(editor), m_diff(diff) {
        float maxX = 0.f;
        for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
            maxX = std::max(maxX, obj->getPositionX());
        }
        if (maxX > 0.f) {
            // continuar despues de lo que ya existe
            m_startX = (static_cast<int>(maxX / 30.f) + 6) * 30.f;
            this->put(CUBE_PORTAL, 0, 45.f);
            this->put(NORMAL_GRAVITY, 1, 45.f);
            this->put(SPEEDS[1].id, 3, 45.f);
        }
        m_col = 10;
    }

    void flat(int length) { m_col += length; }
    void rest() { m_col += this->scaled(m_diff.rest); }

    void speed(std::string_view name) {
        for (auto const& speed : SPEEDS) {
            if (speed.name != name) continue;
            this->put(speed.id, m_col, 45.f);
            m_speed = speed.factor;
            m_col += 4;
        }
    }

    void spikes(int n) {
        n = std::min(n, m_speed < 1.f ? 2 : m_diff.maxSpikes);
        this->floorSpikes(0, n - 1);
        m_col += n;
    }

    void platform(int length, bool spiked) {
        length = this->scaled(length);
        for (int i = 0; i < length; i++) this->cell(BLOCK, m_col + i, 0);
        if (spiked && length >= this->scaled(9)) this->cell(SPIKE, m_col + length / 2 + 1, 1);
        m_col += length;
    }

    // sube con huecos; baja en escalones pegados para no chocar de lado
    void stairs(int steps, bool down) {
        int width = this->scaled(3);
        int stride = width + this->scaled(2);
        for (int s = 0; s < steps; s++) {
            for (int i = 0; i < width; i++) this->cell(BLOCK, m_col + s * stride + i, s);
        }
        m_col += (steps - 1) * stride + width;
        if (down) {
            for (int row = steps - 2; row >= 0; row--) {
                for (int i = 0; i < width; i++) this->cell(BLOCK, m_col + i, row);
                m_col += width;
            }
        }
        m_col += this->scaled(2);
    }

    // plataformas separadas con picos abajo
    void islands(int number) {
        for (int n = 0; n < number; n++) {
            int width = this->scaled(this->random(2, 4));
            for (int i = 0; i < width; i++) this->cell(BLOCK, m_col + i, 0);
            m_col += width;
            if (n + 1 < number) {
                int hole = this->scaled(2);
                this->floorSpikes(0, hole - 1);
                m_col += hole;
            }
        }
    }

    // picos con separacion variable
    void rhythm(int number) {
        for (int n = 0; n < number; n++) {
            this->spikes(this->random(1, 2));
            m_col += this->scaled(this->random(m_diff.rest, m_diff.rest + 3));
        }
    }

    // techo alto sobre picos sueltos
    void tunnel(int number) {
        int spacing = this->scaled(m_diff.rest + 1);
        int length = 3 + number * spacing;
        for (int i = 0; i < length; i++) this->cell(BLOCK, m_col + i, 4);
        for (int n = 0; n < number; n++) this->cell(SPIKE, m_col + 4 + n * spacing, 0);
        m_col += length;
    }

    // pad amarillo que lleva a una plataforma alta
    void ledge(int length) {
        this->put(lookup(PADS, "yellow"), m_col, 2.f);
        this->floorSpikes(2, this->scaled(3));
        int from = this->scaled(4);
        int to = from + this->scaled(length + 2);
        for (int i = from; i < to; i++) this->cell(BLOCK, m_col + i, 1);
        m_col += to + this->scaled(3);
    }

    // tramo pegado al techo con gravedad invertida
    void ceilingRun(int trigger, float triggerY, int length) {
        length = this->scaled(length);
        this->put(trigger, m_col, triggerY);
        for (int i = -2; i < length; i++) this->cell(BLOCK, m_col + i, 4);
        this->floorSpikes(3, length - 5);
        this->put(NORMAL_GRAVITY, m_col + length - 1, 75.f);
        m_col += length + 2;
    }

    void pad(std::string const& color) {
        int id = lookup(PADS, color);
        if (!id) id = lookup(PADS, "yellow");

        if (color == "blue" || color == "spider") return this->ceilingRun(id, 2.f, 14);

        this->put(id, m_col, 2.f);
        int last = color == "pink" ? 2 : color == "red" ? 5 : 4;
        this->floorSpikes(2, this->scaled(last));
        m_col += this->scaled(color == "red" ? 10 : 7);
    }

    void orb(std::string const& color) {
        int id = lookup(ORBS, color);
        if (!id) id = lookup(ORBS, "yellow");

        if (color == "blue" || color == "spider") {
            return this->ceilingRun(id, 45.f, 14);
        }
        if (color == "dash") {
            this->put(id, m_col, 60.f);
            int end = this->scaled(7);
            this->floorSpikes(1, end);
            m_col += end + 3;
            return;
        }
        if (color == "black") {
            this->put(lookup(PADS, "yellow"), m_col, 2.f);
            this->floorSpikes(1, 2);
            this->put(id, m_col + this->scaled(3), 105.f);
            m_col += this->scaled(8);
            return;
        }
        int last = color == "pink" ? 2 : color == "red" ? 4 : 3;
        this->floorSpikes(0, this->scaled(last));
        this->put(id, m_col + this->scaled(2), 60.f);
        m_col += this->scaled(color == "red" ? 10 : 8);
    }

    // nave, ufo, wave y swing: pasillo con techo y piso
    void corridor(int portal, std::vector<int> const& path, bool wave, int gap, bool spikes) {
        constexpr int ROWS = 10;
        gap = std::clamp(gap, m_diff.gap, 7);
        auto column = [&](int low, int height) {
            for (int r = 0; r < low; r++) this->cell(BLOCK, m_col, r);
            for (int r = low + height; r < ROWS; r++) this->cell(BLOCK, m_col, r);
            m_col++;
        };

        this->put(portal, m_col, 45.f);
        m_col += 2;

        int low = 0;
        for (int i = 0; i < 4; i++) column(low, gap);
        for (int target : path) {
            target = std::clamp(target, 0, ROWS - gap - 1);
            int hold = wave ? 1 : this->scaled(this->random(2, 4));
            do {
                if (target > low) low++;
                else if (target < low) low--;
                for (int i = 0; i < hold; i++) column(low, gap);
            } while (low != target);
            // tramo recto, a veces con un pico en el piso o el techo
            int straight = this->scaled(this->random(1, 4));
            for (int i = 0; i < straight; i++) {
                if (spikes && !wave && gap >= 5 && straight >= 3 && i == 1) {
                    bool top = this->random(0, 1) == 1;
                    this->cell(SPIKE, m_col, top ? low + gap - 1 : low, top ? 180.f : 0.f);
                }
                column(low, gap);
            }
        }
        while (low > 0) {
            low--;
            column(low, gap);
            column(low, gap);
        }
        for (int i = 0; i < 4; i++) column(0, 3);
        this->put(CUBE_PORTAL, m_col, 45.f);
        m_col += 2;
    }

    // bola y arana: alternar entre piso y techo
    void surfaces(int portal, int hazards) {
        this->put(portal, m_col, 45.f);
        std::vector<int> cols;
        int col = 8;
        for (int h = 0; h < hazards; h++) {
            cols.push_back(col);
            col += this->scaled(this->random(7, 11));
        }
        int length = col + 5;
        for (int i = 2; i < length; i++) this->cell(BLOCK, m_col + i, 6);
        for (int h = 0; h < hazards; h++) {
            bool top = h % 2 == 1;
            int width = this->random(1, m_diff.maxSpikes);
            for (int i = 0; i < width; i++) {
                this->cell(SPIKE, m_col + cols[h] + i, top ? 5 : 0, top ? 180.f : 0.f);
            }
        }
        m_col += length;
        // dos portales para cubrir desde el piso hasta el techo
        for (float y : {45.f, 135.f}) {
            this->put(NORMAL_GRAVITY, m_col, y);
            this->put(CUBE_PORTAL, m_col + 1, y);
        }
        m_col += 6;
    }

    void robot(std::vector<int> const& heights) {
        this->put(lookup(MODES, "robot"), m_col, 45.f);
        m_col += this->scaled(5);
        for (int h : heights) {
            h = std::clamp(h, 0, 2);
            if (h == 0) {
                this->floorSpikes(0, this->scaled(2));
                m_col += this->scaled(8);
            }
            else {
                for (int i = 0; i < this->scaled(3); i++) {
                    for (int r = 0; r < h; r++) this->cell(BLOCK, m_col + i, r);
                }
                m_col += this->scaled(9);
            }
        }
        this->put(CUBE_PORTAL, m_col, 45.f);
        m_col += 4;
    }

};

std::vector<int> readInts(matjson::Value const& list, size_t limit) {
    std::vector<int> out;
    for (auto const& v : list) {
        if (out.size() >= limit) break;
        out.push_back(readInt(v, 0, 0, 9));
    }
    return out;
}

int buildLayout(LevelEditorLayer* editor, matjson::Value const& plan, std::string const& difficulty) {
    lastLayout.clear();
    Builder b(editor, difficultyFrom(difficulty));

    std::vector<matjson::Value> segments;
    for (auto const& seg : plan["segments"]) {
        if (segments.size() >= 90) break;
        segments.push_back(seg);
    }

    for (size_t i = 0; i < segments.size(); i++) {
        auto const& seg = segments[i];
        auto type = readString(seg["type"], "");

        if (type == "flat") { b.flat(readInt(seg["length"], 4, 1, 20)); continue; }
        if (type == "speed") { b.speed(readString(seg["value"], "1")); continue; }

        if (type == "spike") b.spikes(readInt(seg["count"], 1, 1, 3));
        else if (type == "platform") b.platform(readInt(seg["length"], 4, 3, 12), seg["spiked"].asBool().unwrapOr(false));
        else if (type == "stairs") b.stairs(readInt(seg["steps"], 3, 2, 4), seg["down"].asBool().unwrapOr(false));
        else if (type == "islands") b.islands(readInt(seg["count"], 3, 2, 6));
        else if (type == "rhythm") b.rhythm(readInt(seg["count"], 3, 2, 8));
        else if (type == "tunnel") b.tunnel(readInt(seg["count"], 3, 1, 6));
        else if (type == "ledge") b.ledge(readInt(seg["length"], 5, 3, 10));
        else if (type == "pad") b.pad(readString(seg["color"], "yellow"));
        else if (type == "orb") b.orb(readString(seg["color"], "yellow"));
        else if (type == "robot") {
            auto heights = readInts(seg["heights"], 30);
            if (heights.empty()) {
                for (int k = b.random(3, 7); k > 0; k--) heights.push_back(b.random(0, 2));
            }
            b.robot(heights);
        }
        else if (lookup(MODES, type)) {
            // juntar tramos seguidos del mismo vehiculo
            auto path = readInts(seg["path"], 20);
            int hazards = readInt(seg["count"], 4, 2, 10);
            while (i + 1 < segments.size() && readString(segments[i + 1]["type"], "") == type) {
                auto const& next = segments[++i];
                auto more = readInts(next["path"], 20);
                path.insert(path.end(), more.begin(), more.end());
                hazards += readInt(next["count"], 4, 2, 10);
            }
            if (type == "ball" || type == "spider") {
                b.surfaces(lookup(MODES, type), std::min(hazards, 40));
            }
            else {
                if (path.empty()) {
                    for (int k = b.random(5, 10); k > 0; k--) path.push_back(b.random(0, 5));
                }
                b.corridor(
                    lookup(MODES, type), path, type == "wave",
                    readInt(seg["gap"], b.random(4, 6), 4, 7), seg["spikes"].asBool().unwrapOr(true)
                );
            }
        }
        else continue;

        b.rest();
    }
    return b.count;
}

matjson::Value randomPlan() {
    static std::mt19937 rng(std::random_device{}());
    auto roll = [&](int min, int max) {
        return std::uniform_int_distribution<int>(min, max)(rng);
    };
    auto segments = matjson::Value::array();

    std::vector<std::string> modes, bag;
    for (auto const& [name, id] : MODES) modes.emplace_back(name);
    std::shuffle(modes.begin(), modes.end(), rng);
    int vehicles = roll(4, static_cast<int>(modes.size()));

    std::string last;
    // saca de la bolsa sin repetir hasta vaciarla
    auto take = [&]() {
        if (bag.empty()) {
            for (auto const& [name, id] : PADS) bag.push_back("pad:" + std::string(name));
            for (auto const& [name, id] : ORBS) bag.push_back("orb:" + std::string(name));
            for (auto name : {"spike", "platform", "stairs", "islands", "rhythm", "tunnel", "ledge",
                              "islands", "rhythm", "stairs"}) {
                bag.emplace_back(name);
            }
            std::shuffle(bag.begin(), bag.end(), rng);
        }
        if (bag.size() > 1 && bag.back() == last) std::swap(bag.back(), bag.front());
        last = bag.back();
        bag.pop_back();
        return last;
    };

    for (int m = 0; m < vehicles; m++) {
        auto speed = matjson::Value::object();
        speed["type"] = "speed";
        speed["value"] = std::string(SPEEDS[roll(0, 4)].name);
        segments.push(speed);

        for (int i = roll(1, 5); i > 0; i--) {
            auto name = take();
            auto split = name.find(':');
            auto seg = matjson::Value::object();
            seg["type"] = name.substr(0, split);
            if (split != std::string::npos) seg["color"] = name.substr(split + 1);
            seg["count"] = roll(2, 5);
            seg["length"] = roll(3, 11);
            seg["steps"] = roll(2, 4);
            seg["spiked"] = roll(0, 1) == 1;
            seg["down"] = roll(0, 1) == 1;
            segments.push(seg);
        }

        auto mode = matjson::Value::object();
        mode["type"] = modes[m];
        mode["count"] = roll(3, 8);
        segments.push(mode);
    }

    auto plan = matjson::Value::object();
    plan["segments"] = segments;
    return plan;
}

char const* SYSTEM_PROMPT = R"(You turn a player's request into a Geometry Dash layout plan.
THE REQUEST COMES FIRST. Do exactly what it says, even if it means using only one vehicle,
one speed or a few segment types. "only wave" or "solo wave" means every obstacle segment is wave.
"no orbs" or "sin orbes" means zero orbs. Never add a vehicle, speed, pad or orb the player excluded.
If the request leaves something open, choose it yourself with lots of variety.
The player usually writes in Spanish (nave=ship, bola=ball, arana=spider, onda=wave, pinchos/picos=spikes).

Answer only with JSON: {"summary":"one short Spanish sentence saying what you built","segments":[...]}
Cube segments:
 spike {count 1-3}; rhythm {count 2-8} spaced spikes; platform {length 3-12, spiked bool};
 stairs {steps 2-4, down bool}; islands {count 2-6} platforms over spikes; tunnel {count 1-6};
 ledge {length 3-10} pad up to a high platform; flat {length 1-20};
 pad {color yellow|pink|red|blue|spider}; orb {color yellow|pink|red|blue|black|dash|spider}
Vehicles (the portals are added automatically):
 ship|ufo|wave|swing {path: 4-20 integers 0-5 (corridor floor height; big changes = harder and
 more zigzag), gap 4-7 (smaller = tighter), spikes bool}
 ball|spider {count 2-10 hazards}; robot {heights: 3-20 integers 0-2}
 speed {value "0.5"|"1"|"2"|"3"|"4"} only before a segment, 1 is normal
Length: short = 10-20 segments, normal = 25-45, long = 50-90.
Do not repeat identical segments in a row; vary every parameter.)";

std::string makePrompt(std::string const& request, std::string const& difficulty) {
    static std::mt19937 rng(std::random_device{}());
    return fmt::format(
        "Request: {}\nDifficulty selected: {}\nVariation seed: {}", request, difficulty, rng()
    );
}

class AutoLayoutPopup : public Popup {
    Ref<LevelEditorLayer> m_editor;
    TextInput* m_input = nullptr;
    CCLabelBMFont* m_status = nullptr;
    async::TaskHolder<web::WebResponse> m_request;
    bool m_busy = false;
    ButtonSprite* m_difficultyLabel = nullptr;
    std::vector<std::string> m_models;
    size_t m_attempt = 0;
    std::string m_prompt;

    bool setup(LevelEditorLayer* editor) {
        if (!Popup::init(360.f, 230.f)) return false;
        m_editor = editor;
        this->setTitle("AutoLayout IA");

        m_input = TextInput::create(300.f, "Ej: nivel facil con una parte de nave");
        m_input->setCommonFilter(CommonFilter::Any);
        m_input->setMaxCharCount(300);
        m_mainLayer->addChildAtPosition(m_input, Anchor::Center, {0.f, 45.f});

        m_status = CCLabelBMFont::create("", "bigFont.fnt");
        m_status->setScale(.35f);
        m_mainLayer->addChildAtPosition(m_status, Anchor::Center, {0.f, 12.f});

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
        int count = buildLayout(m_editor, plan, difficulty());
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
        this->finish(randomPlan());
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
        m_prompt = makePrompt(m_input->getString(), difficulty());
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
        if (!value["segments"].isArray() || value["segments"].size() == 0) {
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
