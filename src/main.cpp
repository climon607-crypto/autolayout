#include <Geode/Geode.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>

#include <algorithm>
#include <random>

using namespace geode::prelude;

namespace {

// IDs de objetos del juego
constexpr int BLOCK = 1, SPIKE = 8, CUBE_PORTAL = 12, SHIP_PORTAL = 13, PAD = 35, ORB = 36;

struct Difficulty {
    int maxSpikes;
    int rest;     // bloques libres entre obstaculos
    int shipGap;  // alto del pasillo de nave
};

Difficulty difficultyFrom(std::string const& name) {
    if (name == "easy") return {1, 7, 6};
    if (name == "hard") return {3, 5, 4};
    return {2, 6, 5};
}

int readInt(matjson::Value const& v, int fallback, int min, int max) {
    return std::clamp(static_cast<int>(v.asInt().unwrapOr(fallback)), min, max);
}

// Construye el layout por columnas (1 columna = 1 bloque = 30 unidades)
class Builder {
    LevelEditorLayer* m_editor;
    float m_startX;
    int m_col = 0;

    void put(int id, int col, float y) {
        // en el editor el suelo esta en y = 90
        m_editor->createObject(id, {m_startX + col * 30.f + 15.f, 90.f + y}, false);
        count++;
    }
    void cell(int id, int col, int row) { this->put(id, col, row * 30.f + 15.f); }

public:
    int count = 0;

    explicit Builder(LevelEditorLayer* editor) : m_editor(editor), m_startX(0.f) {
        float maxX = 0.f;
        for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) {
            maxX = std::max(maxX, obj->getPositionX());
        }
        if (maxX > 0.f) {
            // continuar despues de lo que ya existe
            m_startX = (static_cast<int>(maxX / 30.f) + 6) * 30.f;
            this->put(CUBE_PORTAL, 0, 45.f);
        }
        m_col = 10;
    }

    void flat(int length) { m_col += length; }

    void spikes(int n) {
        for (int i = 0; i < n; i++) this->cell(SPIKE, m_col + i, 0);
        m_col += n;
    }

    void platform(int length) {
        for (int i = 0; i < length; i++) this->cell(BLOCK, m_col + i, 0);
        m_col += length;
    }

    void stairs(int steps) {
        for (int s = 0; s < steps; s++) {
            for (int i = 0; i < 3; i++) this->cell(BLOCK, m_col + s * 5 + i, s);
        }
        m_col += steps * 5;
    }

    void pad() {
        this->put(PAD, m_col, 2.f);
        for (int i = 2; i <= 4; i++) this->cell(SPIKE, m_col + i, 0);
        m_col += 8;
    }

    void orb() {
        for (int i = 0; i < 4; i++) this->cell(SPIKE, m_col + i, 0);
        this->put(ORB, m_col + 2, 60.f);
        m_col += 8;
    }

    void ship(std::vector<int> const& path, int gap) {
        constexpr int ROWS = 10;
        auto column = [&](int low, int height) {
            for (int r = 0; r < low; r++) this->cell(BLOCK, m_col, r);
            for (int r = low + height; r < ROWS; r++) this->cell(BLOCK, m_col, r);
            m_col++;
        };

        this->put(SHIP_PORTAL, m_col, 45.f);
        m_col += 2;

        int low = 0;
        for (int i = 0; i < 4; i++) column(low, gap);
        for (int target : path) {
            target = std::clamp(target, 0, ROWS - gap - 1);
            // cambios suaves: un bloque cada 3 columnas
            do {
                if (target > low) low++;
                else if (target < low) low--;
                for (int i = 0; i < 3; i++) column(low, gap);
            } while (low != target);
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
};

int buildLayout(LevelEditorLayer* editor, matjson::Value const& plan) {
    auto diff = difficultyFrom(plan["difficulty"].asString().unwrapOr("normal"));
    Builder b(editor);
    int used = 0;

    for (auto const& seg : plan["segments"]) {
        if (++used > 80) break;
        auto type = seg["type"].asString().unwrapOr("");

        if (type == "spike") b.spikes(readInt(seg["count"], 1, 1, diff.maxSpikes));
        else if (type == "platform") b.platform(readInt(seg["length"], 4, 3, 8));
        else if (type == "stairs") b.stairs(readInt(seg["steps"], 3, 2, 4));
        else if (type == "pad") b.pad();
        else if (type == "orb") b.orb();
        else if (type == "ship") {
            std::vector<int> path;
            for (auto const& v : seg["path"]) {
                if (path.size() >= 16) break;
                path.push_back(readInt(v, 0, 0, 9));
            }
            if (path.empty()) path = {2, 4, 1, 3};
            b.ship(path, diff.shipGap);
        }
        else if (type != "flat") continue;

        b.flat(type == "flat" ? readInt(seg["length"], 4, 1, 20) : diff.rest);
    }
    return b.count;
}

matjson::Value randomPlan() {
    static std::mt19937 rng(std::random_device{}());
    auto roll = [&](int min, int max) {
        return std::uniform_int_distribution<int>(min, max)(rng);
    };
    static char const* types[] = {"spike", "spike", "platform", "stairs", "pad", "orb"};

    auto segments = matjson::Value::array();
    for (int i = 0; i < 30; i++) {
        auto seg = matjson::Value::object();
        if (i == 15) {
            seg["type"] = "ship";
            auto path = matjson::Value::array();
            for (int k = 0; k < 6; k++) path.push(roll(0, 4));
            seg["path"] = path;
        }
        else {
            seg["type"] = types[roll(0, 5)];
            seg["count"] = roll(1, 2);
            seg["length"] = roll(3, 7);
            seg["steps"] = roll(2, 4);
        }
        segments.push(seg);
    }
    auto plan = matjson::Value::object();
    plan["difficulty"] = "normal";
    plan["segments"] = segments;
    return plan;
}

std::string makePrompt(std::string const& request) {
    return
        "You design Geometry Dash layouts. Answer only with JSON shaped like "
        "{\"difficulty\":\"easy|normal|hard\",\"segments\":[...]}. "
        "Segment types: {\"type\":\"flat\",\"length\":1-20}, {\"type\":\"spike\",\"count\":1-3}, "
        "{\"type\":\"platform\",\"length\":3-8}, {\"type\":\"stairs\",\"steps\":2-4}, "
        "{\"type\":\"pad\"}, {\"type\":\"orb\"}, "
        "{\"type\":\"ship\",\"path\":[up to 16 integers 0-5, corridor floor height]}. "
        "Use 20 to 60 segments, vary them and follow this request: " + request;
}

class AutoLayoutPopup : public Popup {
    Ref<LevelEditorLayer> m_editor;
    TextInput* m_input = nullptr;
    CCLabelBMFont* m_status = nullptr;
    async::TaskHolder<web::WebResponse> m_request;
    bool m_busy = false;

    bool setup(LevelEditorLayer* editor) {
        if (!Popup::init(360.f, 200.f)) return false;
        m_editor = editor;
        this->setTitle("AutoLayout IA");

        m_input = TextInput::create(300.f, "Ej: nivel facil con una parte de nave");
        m_input->setCommonFilter(CommonFilter::Any);
        m_input->setMaxCharCount(200);
        m_mainLayer->addChildAtPosition(m_input, Anchor::Center, {0.f, 25.f});

        m_status = CCLabelBMFont::create("", "bigFont.fnt");
        m_status->setScale(.35f);
        m_mainLayer->addChildAtPosition(m_status, Anchor::Center, {0.f, -15.f});

        this->addButton("Con IA", -110.f, menu_selector(AutoLayoutPopup::onAI));
        this->addButton("Aleatorio", 0.f, menu_selector(AutoLayoutPopup::onRandom));
        this->addButton("Clave", 110.f, menu_selector(AutoLayoutPopup::onSettings));
        return true;
    }

    void addButton(char const* text, float x, SEL_MenuHandler handler) {
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(.75f);
        auto button = CCMenuItemSpriteExtra::create(sprite, this, handler);
        m_buttonMenu->addChildAtPosition(button, Anchor::Bottom, {x, 35.f});
    }

    void status(std::string const& text) {
        m_status->setString(text.c_str());
        m_status->limitLabelWidth(320.f, .35f, .1f);
    }

    void finish(matjson::Value const& plan) {
        int count = buildLayout(m_editor, plan);
        Notification::create(fmt::format("Layout listo: {} objetos", count), NotificationIcon::Success)->show();
        this->onClose(nullptr);
    }

    void onSettings(CCObject*) {
        openSettingsPopup(Mod::get());
    }

    void onRandom(CCObject*) {
        if (m_busy) return;
        this->finish(randomPlan());
    }

    void onAI(CCObject*) {
        if (m_busy) return;
        auto key = Mod::get()->getSettingValue<std::string>("api-key");
        auto model = Mod::get()->getSettingValue<std::string>("model");
        if (key.empty()) return this->status("Primero pon tu API key (boton Clave)");
        if (m_input->getString().empty()) return this->status("Escribe que layout quieres");

        auto part = matjson::Value::object();
        part["text"] = makePrompt(m_input->getString());
        auto parts = matjson::Value::array();
        parts.push(part);
        auto content = matjson::Value::object();
        content["parts"] = parts;
        auto contents = matjson::Value::array();
        contents.push(content);
        auto config = matjson::Value::object();
        config["responseMimeType"] = "application/json";
        auto body = matjson::Value::object();
        body["contents"] = contents;
        body["generationConfig"] = config;

        auto request = web::WebRequest();
        request.header("x-goog-api-key", key);
        request.bodyJSON(body);
        request.timeout(asp::Duration::fromSecs(60));

        m_busy = true;
        this->status("Pensando...");
        m_request.spawn(
            request.post(fmt::format(
                "https://generativelanguage.googleapis.com/v1beta/models/{}:generateContent", model
            )),
            [this](web::WebResponse response) { this->onResponse(response); }
        );
    }

    void onResponse(web::WebResponse const& response) {
        m_busy = false;
        if (!response.ok()) {
            log::warn("Gemini {}: {}", response.code(), response.string().unwrapOr(""));
            return this->status(fmt::format("Error {} (revisa clave, modelo o limite)", response.code()));
        }
        auto json = response.json().unwrapOr(matjson::Value());
        auto text = json["candidates"][0]["content"]["parts"][0]["text"].asString().unwrapOr("");
        auto plan = matjson::parse(text);
        if (plan.isErr()) return this->status("La IA respondio algo raro, intenta otra vez");
        auto value = plan.unwrap();
        if (!value["segments"].isArray() || value["segments"].size() == 0) {
            return this->status("La IA no devolvio obstaculos, intenta otra vez");
        }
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
