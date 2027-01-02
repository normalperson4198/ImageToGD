#include <Geode/Geode.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include "art.hpp"
#include "builder.hpp"
#include "fit.hpp"
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/GeodeUI.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

using namespace geode::prelude;

static void alert(std::string const& text) {
    FLAlertLayer::create("Image Importer", text, "OK")->show();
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
    float blocks = static_cast<float>(mod->getSettingValue<int64_t>("image-blocks"));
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

    // editor units per picture pixel, so the longer side is `blocks` blocks (30 units each)
    float px = blocks * 30.f / std::max(outW, outH);

    float seconds = static_cast<float>(mod->getSettingValue<int64_t>("build-seconds"));

    auto finish = [=](LevelEditorLayer* editor, std::vector<art::Shape> const& fitted) {
        auto win = CCDirector::get()->getWinSize();
        auto center = editor->m_objectLayer->convertToNodeSpace(win / 2);
        float left = center.x - outW * px / 2.f;
        float top = center.y + outH * px / 2.f;

        std::vector<build::Piece> pieces;
        pieces.reserve(fitted.size() + shapes.size());
        auto add = [&](int object, float x, float y, float w, float h, float angle, art::Color c, int z, bool ellipse) {
            pieces.push_back({ object, { left + x * px, top - y * px }, w, h, angle,
                static_cast<int>(std::lround(c.r)), static_cast<int>(std::lround(c.g)),
                static_cast<int>(std::lround(c.b)), layer, z, ellipse });
        };
        int z = 0;
        for (auto const& f : fitted) {
            float grow = px * (f.ellipse ? dotScale : 1.f);
            add(f.ellipse ? dotId : id, f.x, f.y, f.w * grow, f.h * grow, f.angle, f.color, z++, f.ellipse);
        }
        for (auto const& s : shapes) {
            float grow = px * (dots ? dotScale : 1.f);
            add(dots ? dotId : id, s.x + s.w / 2.f, s.y + s.h / 2.f, s.w * grow, s.h * grow, 0.f, palette[s.color], s.z, dots);
        }

        if (pieces.empty()) return alert("The image is fully transparent.");
        if (!build::Builder::start(editor, pieces, seconds)) alert("One of the object IDs in the mod settings does not exist.");
    };

    if (!shaped) return finish(editor, {});

    // fitting takes a while, so it runs off the main thread
    s_busy = true;
    auto note = Notification::create("Planning image... 0%", NotificationIcon::Loading, 0.f);
    note->show();
    std::thread([=, editor = Ref<LevelEditorLayer>(editor), note = Ref<Notification>(note),
                 source = std::move(fitSource), solid = std::move(fitSolid)]() mutable {
        art::Options options;
        options.passes = passes;
        art::Fitter fitter(source, solid, outW, outH, options);
        auto fitted = fitter.run(maxObjects, [raw = note.data()](int percent) {
            queueInMainThread([note = raw, percent] {
                if (s_busy) note->setString(fmt::format("Planning image... {}%", percent));
            });
        }, nullptr);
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
        if (!Popup::init(260.f, 280.f)) return false;
        m_editor = editor;
        this->setTitle("Import Image");

        auto label = CCLabelBMFont::create("Max objects", "goldFont.fnt");
        label->setScale(.6f);
        m_mainLayer->addChildAtPosition(label, Anchor::Center, { -60.f, 48.f });

        m_max = TextInput::create(90.f, "1000");
        m_max->setCommonFilter(CommonFilter::Uint);
        m_max->setString("1000");
        m_mainLayer->addChildAtPosition(m_max, Anchor::Center, { -60.f, 22.f });

        auto sizeLabel = CCLabelBMFont::create("Size (blocks)", "goldFont.fnt");
        sizeLabel->setScale(.55f);
        m_mainLayer->addChildAtPosition(sizeLabel, Anchor::Center, { 60.f, 48.f });

        // saved as the mod setting, so it is remembered next time
        auto size = TextInput::create(90.f, "7");
        size->setCommonFilter(CommonFilter::Uint);
        size->setString(fmt::format("{}", Mod::get()->getSettingValue<int64_t>("image-blocks")));
        size->setCallback([](std::string const& text) {
            if (auto value = numFromString<int>(text)) {
                Mod::get()->setSettingValue<int64_t>("image-blocks", std::clamp(value.unwrap(), 1, 100));
            }
        });
        m_mainLayer->addChildAtPosition(size, Anchor::Center, { 60.f, 22.f });

        auto settings = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("All settings"), this, menu_selector(ImportPopup::onSettings));
        settings->setScale(.65f);
        settings->m_baseScale = .65f;
        m_buttonMenu->addChildAtPosition(settings, Anchor::Center, { 0.f, -120.f });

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

    // closes this window too, so it never shows an out-of-date size
    void onSettings(CCObject*) {
        openSettingsPopup(Mod::get());
        this->onClose(nullptr);
    }

    // imports the newest image in the mod's config folder
    void onFolder(CCObject*) {
        if (s_busy || build::Builder::active(m_editor)) return alert("Still building the last image.");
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
        if (s_busy || build::Builder::active(m_editor)) return alert("Still building the last image.");
        int maxObjects = std::clamp(numFromString<int>(m_max->getString()).unwrapOr(1000), 10, 10000);
        std::string style = STYLES[m_style];
        file::FilePickOptions options;
        options.filters = {{ "Images", { "*.png", "*.jpg", "*.jpeg", "*.bmp" } }};

        async::spawn(
            file::pick(file::PickMode::OpenFile, options),
            [editor = m_editor, style, maxObjects](Result<std::optional<std::filesystem::path>> result) {
                if (!result) return alert("Could not open the file picker.");
                auto path = result.unwrap();
                if (path && editor->getParent() && !s_busy && !build::Builder::active(editor)) importImage(editor, *path, style, maxObjects);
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

        // finish the picture now, so saving or leaving never keeps half of it
        if (auto builder = build::Builder::active(editor)) builder->finish();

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
