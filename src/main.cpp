#include <Geode/Geode.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include "art.hpp"
#include "fit.hpp"
#include <Geode/ui/TextInput.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

using namespace geode::prelude;

static void alert(std::string const& text) {
    FLAlertLayer::create("Image Importer", text, "OK")->show();
}

// GD HSV string applied on top of the constant white channel (1011)
static std::string toHsv(int r, int g, int b) {
    float rf = r / 255.f, gf = g / 255.f, bf = b / 255.f;
    float mx = std::max({rf, gf, bf});
    float d = mx - std::min({rf, gf, bf});
    float h = 0.f;
    if (d > 0.f) {
        if (mx == rf) h = 60.f * std::fmod((gf - bf) / d, 6.f);
        else if (mx == gf) h = 60.f * ((bf - rf) / d + 2.f);
        else h = 60.f * ((rf - gf) / d + 4.f);
    }
    if (h > 180.f) h -= 360.f;
    if (h < -180.f) h += 360.f;
    float s = mx > 0.f ? d / mx : 0.f;
    return fmt::format("{}a{:.3f}a{:.3f}a1a1", static_cast<int>(std::round(h)), s, mx - 1.f);
}

static std::atomic_bool s_busy = false;

static void importImage(LevelEditorLayer* editor, std::filesystem::path const& path, std::string const& style, int maxObjects) {
    auto data = file::readBinary(path);
    if (!data) return alert("Could not read that file.");
    auto bytes = data.unwrap();

    int w = 0, h = 0, channels = 0;
    auto pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
    if (!pixels) return alert("Unsupported image. Use PNG, JPG or BMP.");

    auto mod = Mod::get();
    bool shaped = style == "Shapes";
    int passes = static_cast<int>(mod->getSettingValue<int64_t>("quality"));
    int maxSize = static_cast<int>(mod->getSettingValue<int64_t>(shaped ? "shapes-size" : "max-size"));
    float px = static_cast<float>(mod->getSettingValue<int64_t>("pixel-size"));
    int colors = static_cast<int>(mod->getSettingValue<int64_t>("colors"));
    int dotId = static_cast<int>(mod->getSettingValue<int64_t>("dot-object-id"));
    float dotScale = mod->getSettingValue<int64_t>("dot-size") / 100.f;
    int id = static_cast<int>(mod->getSettingValue<int64_t>("object-id"));
    int layer = static_cast<int>(mod->getSettingValue<int64_t>("editor-layer"));

    float shrink = std::min(1.f, static_cast<float>(maxSize) / std::max(w, h));
    int outW = std::max(1, static_cast<int>(w * shrink));
    int outH = std::max(1, static_cast<int>(h * shrink));

    bool dots = style == "Dots";
    std::vector<art::Color> palette;
    std::vector<art::Color> fitSource;
    std::vector<bool> fitSolid;
    std::vector<art::Rect> shapes;
    while (true) {
    // average each block of source pixels, which keeps edges smoother than picking one
    std::vector<art::Color> source(outW * outH);
    std::vector<bool> solid(outW * outH, false);
    for (int y = 0; y < outH; y++) {
        for (int x = 0; x < outW; x++) {
            float r = 0, g = 0, b = 0;
            int n = 0, total = 0;
            for (int sy = y * h / outH; sy < (y + 1) * h / outH; sy++) {
                for (int sx = x * w / outW; sx < (x + 1) * w / outW; sx++) {
                    auto p = pixels + 4 * (sy * w + sx);
                    total++;
                    if (p[3] < 128) continue;
                    r += p[0]; g += p[1]; b += p[2]; n++;
                }
            }
            if (n * 2 < total || !n) continue;
            source[y * outW + x] = { r / n, g / n, b / n };
            solid[y * outW + x] = true;
        }
    }
    if (shaped) {
        fitSource = std::move(source);
        fitSolid = std::move(solid);
        break;
    }
    auto grid = art::quantize(source, solid, colors, palette);
    shapes.clear();
    if (dots || style == "Pixels") {
        for (int i = 0; i < outW * outH; i++)
            if (grid[i] >= 0) shapes.push_back({ i % outW, i / outW, 1, 1, grid[i], 0 });
    } else {
        shapes = art::cover(grid, outW, outH, static_cast<int>(palette.size()), style == "Smart");
    }
    if (static_cast<int>(shapes.size()) <= maxObjects || std::max(outW, outH) <= 8) break;
    outW = std::max(1, outW * 9 / 10);
    outH = std::max(1, outH * 9 / 10);
    }
    stbi_image_free(pixels);

    auto finish = [=](LevelEditorLayer* editor, std::vector<art::Shape> const& fitted) {
    auto win = CCDirector::get()->getWinSize();
    auto center = editor->m_objectLayer->convertToNodeSpace(win / 2);
    float left = center.x - outW * px / 2.f;
    float top = center.y + outH * px / 2.f;

    std::string objects;
    int count = static_cast<int>(shaped ? fitted.size() : shapes.size());
    int z = 0;
    for (auto const& f : fitted) {
        objects += fmt::format(
            "1,{},2,{:.3f},3,{:.3f},6,{:.2f},128,{:.4f},129,{:.4f},21,1011,41,1,43,{},20,{},25,{},121,1,64,1,67,1;",
            f.ellipse ? dotId : id, left + f.x * px, top - f.y * px, f.angle * 57.29578f,
            f.w * px / 30.f * (f.ellipse ? dotScale : 1.f), f.h * px / 30.f * (f.ellipse ? dotScale : 1.f),
            toHsv(static_cast<int>(f.color.r), static_cast<int>(f.color.g), static_cast<int>(f.color.b)),
            layer, z++
        );
    }
    for (auto const& s : shapes) {
        auto c = palette[s.color];
        float scale = px / 30.f * (dots ? dotScale : 1.f);
        objects += fmt::format(
            "1,{},2,{:.3f},3,{:.3f},128,{:.4f},129,{:.4f},21,1011,41,1,43,{},20,{},25,{},121,1,64,1,67,1;",
            dots ? dotId : id,
            left + (s.x + s.w / 2.f) * px,
            top - (s.y + s.h / 2.f) * px,
            s.w * scale,
            s.h * scale,
            toHsv(static_cast<int>(c.r), static_cast<int>(c.g), static_cast<int>(c.b)),
            layer,
            s.z
        );
    }

    if (!count) return alert("The image is fully transparent.");
    editor->createObjectsFromString(objects, true, true);
    alert(fmt::format("Added {} objects on editor layer {}. Save the level to keep them.", count, layer));
    };

    if (!shaped) return finish(editor, {});

    // fitting takes a while, so it runs off the main thread
    s_busy = true;
    auto note = Notification::create("Building image... 0%", NotificationIcon::Loading, 0.f);
    note->show();
    std::thread([=, editor = Ref<LevelEditorLayer>(editor), note = Ref<Notification>(note),
                 source = std::move(fitSource), solid = std::move(fitSolid)]() mutable {
        auto fitted = art::fit(source, solid, outW, outH, maxObjects, passes, [raw = note.data()](int percent) {
            queueInMainThread([note = raw, percent] {
                if (s_busy) note->setString(fmt::format("Building image... {}%", percent));
            });
        });
        // the refs are moved so they are only released on the main thread
        queueInMainThread([finish, fitted = std::move(fitted), editor = std::move(editor), note = std::move(note)] {
            s_busy = false;
            note->hide();
            if (editor->getParent()) finish(editor, fitted);
            else alert("The editor was closed, so nothing was added.");
        });
    }).detach();
}

class ImportPopup : public Popup {
protected:
    Ref<LevelEditorLayer> m_editor;
    TextInput* m_max = nullptr;
    ButtonSprite* m_styleSprite = nullptr;
    size_t m_style = 0;
    static constexpr std::array<char const*, 5> STYLES = { "Shapes", "Smart", "Rectangles", "Pixels", "Dots" };

    bool init(LevelEditorLayer* editor) {
        if (!Popup::init(260.f, 230.f)) return false;
        m_editor = editor;
        this->setTitle("Import Image");

        auto label = CCLabelBMFont::create("Max objects", "goldFont.fnt");
        label->setScale(.6f);
        m_mainLayer->addChildAtPosition(label, Anchor::Center, { 0.f, 48.f });

        m_max = TextInput::create(120.f, "1000");
        m_max->setCommonFilter(CommonFilter::Uint);
        m_max->setString("1000");
        m_mainLayer->addChildAtPosition(m_max, Anchor::Center, { 0.f, 22.f });

        m_styleSprite = ButtonSprite::create(STYLES[0], 120, true, "bigFont.fnt", "GJ_button_04.png", 30.f, .6f);
        auto style = CCMenuItemSpriteExtra::create(m_styleSprite, this, menu_selector(ImportPopup::onStyle));
        m_buttonMenu->addChildAtPosition(style, Anchor::Center, { 0.f, -20.f });

        auto choose = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Choose image"), this, menu_selector(ImportPopup::onChoose));
        m_buttonMenu->addChildAtPosition(choose, Anchor::Center, { 0.f, -56.f });

        // no system dialog, which can end up stuck behind a fullscreen game
        auto folder = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Use folder image"), this, menu_selector(ImportPopup::onFolder));
        folder->setScale(.8f);
        folder->m_baseScale = .8f;
        m_buttonMenu->addChildAtPosition(folder, Anchor::Center, { 0.f, -90.f });
        return true;
    }

    void onStyle(CCObject*) {
        m_style = (m_style + 1) % STYLES.size();
        m_styleSprite->setString(STYLES[m_style]);
    }

    // imports the newest image in the mod's config folder
    void onFolder(CCObject*) {
        if (s_busy) return alert("Still building the last image.");
        auto dir = Mod::get()->getConfigDir();
        std::error_code ec;
        std::filesystem::path newest;
        std::filesystem::file_time_type newestTime {};
        for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            auto ext = string::toLower(string::pathToString(it->path().extension()));
            if (ext != ".png" && ext != ".jpg" && ext != ".jpeg" && ext != ".bmp") continue;
            std::error_code timeError;
            auto time = it->last_write_time(timeError);
            if (timeError || (!newest.empty() && time <= newestTime)) continue;
            newest = it->path();
            newestTime = time;
        }
        if (newest.empty()) return alert(fmt::format("Put a PNG, JPG or BMP into:\n{}", string::pathToString(dir)));
        int maxObjects = std::clamp(numFromString<int>(m_max->getString()).unwrapOr(1000), 10, 10000);
        importImage(m_editor, newest, STYLES[m_style], maxObjects);
        this->onClose(nullptr);
    }

    void onChoose(CCObject*) {
        if (s_busy) return alert("Still building the last image.");
        int maxObjects = std::clamp(numFromString<int>(m_max->getString()).unwrapOr(1000), 10, 10000);
        std::string style = STYLES[m_style];
        file::FilePickOptions options;
        options.filters = {{ "Images", { "*.png", "*.jpg", "*.jpeg", "*.bmp" } }};

        async::spawn(
            file::pick(file::PickMode::OpenFile, options),
            [editor = m_editor, style, maxObjects](Result<std::optional<std::filesystem::path>> result) {
                if (!result) return alert("Could not open the file picker.");
                auto path = result.unwrap();
                if (path && editor->getParent() && !s_busy) importImage(editor, *path, style, maxObjects);
            }
        );
        this->onClose(nullptr);
    }

public:
    static ImportPopup* create(LevelEditorLayer* editor) {
        auto popup = new ImportPopup;
        if (popup->init(editor)) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

class $modify(ImportPauseLayer, EditorPauseLayer) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorPauseLayer::init(editor)) return false;

        auto menu = this->getChildByID("actions-menu");
        if (!menu) return true;

        auto button = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Import\nImage", 30, true, "bigFont.fnt", "GJ_button_04.png", 30.f, 0.4f),
            this,
            menu_selector(ImportPauseLayer::onImport)
        );
        button->setID("import-image-button"_spr);
        menu->addChild(button);
        menu->updateLayout();
        return true;
    }

    void onImport(CCObject*) {
        ImportPopup::create(m_editorLayer)->show();
    }
};
