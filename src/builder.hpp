#pragma once
#include <Geode/Geode.hpp>

#include <algorithm>
#include <cmath>
#include <random>
#include <string>
#include <vector>

// Places the picture object by object, the way a person would: move the cursor,
// drag the shape out to size, let go, next one.
namespace build {
using namespace geode::prelude;

// One object to place. Sizes are in editor units, angle in radians, clockwise.
struct Piece {
    int id;
    CCPoint pos;
    float w, h, angle;
    int r, g, b, layer, z;
    bool ellipse;
};

inline constexpr char const* NODE_ID = "builder"_spr;

inline std::string toHsv(int r, int g, int b) {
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
    // GD HSV string applied on top of the constant white channel (1011)
    return fmt::format("{}a{:.3f}a{:.3f}a1a1", static_cast<int>(std::round(h)), s, mx - 1.f);
}

class Builder : public CCNode {
    LevelEditorLayer* m_editor = nullptr;  // our parent, so it outlives us
    std::vector<Piece> m_pieces;
    std::vector<std::string> m_strings;
    std::vector<float> m_times;
    Ref<CCArray> m_placed;
    Ref<CCDrawNode> m_cursor;
    Ref<CCMenu> m_menu;
    CCLabelBMFont* m_label = nullptr;
    size_t m_next = 0;
    float m_clock = 0.f;
    CCPoint m_from {};
    std::mt19937 m_rng { std::random_device {}() };
    bool m_done = false;

    // the real size of an object, so any object ID scales correctly
    static CCSize measure(LevelEditorLayer* editor, int id) {
        auto made = editor->createObjectsFromString(fmt::format("1,{},2,0,3,0;", id), true, true);
        if (!made || !made->count()) return { 0.f, 0.f };
        auto object = static_cast<GameObject*>(made->objectAtIndex(0));
        auto size = object->getContentSize();
        editor->removeObject(object, true);
        return { size.width > 1.f ? size.width : 30.f, size.height > 1.f ? size.height : 30.f };
    }

    // Big shapes stay first. Inside each stage the next shape is a nearby one of a similar color.
    static std::vector<Piece> humanOrder(std::vector<Piece> const& in) {
        std::vector<Piece> out;
        out.reserve(in.size());
        size_t start = 0;
        for (float end : { .03f, .12f, .35f, 1.f }) {
            size_t stop = std::max(start, static_cast<size_t>(in.size() * end));
            std::vector<Piece> stage(in.begin() + start, in.begin() + stop);
            start = stop;
            while (!stage.empty()) {
                size_t best = 0;
                if (!out.empty()) {
                    auto const& last = out.back();
                    float bestCost = 1e30f;
                    for (size_t i = 0; i < stage.size(); i++) {
                        auto const& p = stage[i];
                        float color = std::abs(p.r - last.r) + std::abs(p.g - last.g) + std::abs(p.b - last.b);
                        float cost = ccpDistance(p.pos, last.pos) + color * .25f;
                        if (cost < bestCost) { bestCost = cost; best = i; }
                    }
                }
                out.push_back(stage[best]);
                stage[best] = stage.back();
                stage.pop_back();
            }
        }
        return out;
    }

    // slow and careful at the start, quicker as it goes, with the odd pause to look
    void schedule(float seconds) {
        std::uniform_real_distribution<float> jitter(.65f, 1.35f), chance(0.f, 1.f);
        float total = 0.f;
        for (size_t i = 0; i < m_pieces.size(); i++) {
            float t = (1.f + 5.f / (1.f + i / 25.f)) * jitter(m_rng);
            if (chance(m_rng) < .015f) t *= 5.f;
            m_times.push_back(t);
            total += t;
        }
        for (auto& t : m_times) t *= seconds / total;
    }

    void place(size_t from, size_t to) {
        if (from >= to) return;
        std::string text;
        for (size_t i = from; i < to; i++) text += m_strings[i];
        if (auto made = m_editor->createObjectsFromString(text, true, true)) m_placed->addObjectsFromArray(made);
    }

    void drawCursor(Piece const& p, float t) {
        m_cursor->clear();
        float c = std::cos(p.angle), s = std::sin(p.angle);
        // (u, v) in -0.5..0.5 inside the shape, image y points down
        auto at = [&](float u, float v, float grow) {
            float dx = (-.5f + (u + .5f) * grow) * p.w, dy = (-.5f + (v + .5f) * grow) * p.h;
            return ccp(p.pos.x + dx * c - dy * s, p.pos.y - (dx * s + dy * c));
        };
        float zoom = std::max(.1f, m_editor->m_objectLayer->getScale());
        auto corner = at(-.5f, -.5f, 1.f);
        CCPoint tip;
        // first glide to the corner, then drag the shape out from it
        if (t < .4f) {
            float k = t / .4f;
            k = k * k * (3.f - 2.f * k);
            tip = ccp(m_from.x + (corner.x - m_from.x) * k, m_from.y + (corner.y - m_from.y) * k);
        } else {
            float k = std::min(1.f, (t - .4f) / .6f);
            k = 1.f - (1.f - k) * (1.f - k);
            CCPoint verts[20];
            unsigned count = p.ellipse ? 20 : 4;
            if (p.ellipse) {
                for (unsigned i = 0; i < count; i++) {
                    float a = i * 6.2831853f / count;
                    verts[i] = at(std::cos(a) * .5f, std::sin(a) * .5f, k);
                }
            } else {
                verts[0] = at(-.5f, -.5f, k); verts[1] = at(.5f, -.5f, k);
                verts[2] = at(.5f, .5f, k); verts[3] = at(-.5f, .5f, k);
            }
            ccColor4F fill { p.r / 255.f, p.g / 255.f, p.b / 255.f, .75f };
            m_cursor->drawPolygon(verts, count, fill, .6f / zoom, ccc4f(1.f, 1.f, 1.f, .9f));
            tip = at(.5f, .5f, k);
        }
        m_cursor->drawDot(tip, 4.f / zoom, ccc4f(0.f, 0.f, 0.f, .8f));
        m_cursor->drawDot(tip, 2.5f / zoom, ccc4f(1.f, 1.f, 1.f, 1.f));
    }

    void update(float dt) override {
        if (m_done || m_editor->m_playbackMode != PlaybackMode::Not) return;
        // a lag spike should not make a chunk of the picture appear at once
        m_clock += std::min(dt, 1.f / 20.f);
        size_t end = m_next;
        while (end < m_pieces.size() && end - m_next < 40 && m_clock >= m_times[end]) {
            m_clock -= m_times[end];
            end++;
        }
        if (end > m_next) {
            place(m_next, end);
            m_from = m_pieces[end - 1].pos;
            m_next = end;
            m_label->setString(fmt::format("{} / {}", m_next, m_pieces.size()).c_str());
        }
        if (m_next == m_pieces.size()) return this->finish();
        drawCursor(m_pieces[m_next], std::min(1.f, m_clock / std::max(.001f, m_times[m_next])));
    }

    void onSkip(CCObject*) { this->finish(); }

    void onCancel(CCObject*) {
        m_done = true;
        for (auto object : CCArrayExt<GameObject*>(m_placed)) {
            m_editor->removeObject(object, true);
        }
        this->close();
    }

    // removal waits a frame: we may be inside our own update or button press
    void close() {
        m_cursor->setVisible(false);
        m_menu->setVisible(false);
        m_menu->setEnabled(false);
        queueInMainThread([self = Ref<Builder>(this)] {
            self->m_cursor->removeFromParent();
            self->m_menu->removeFromParent();
            self->removeFromParent();
        });
    }

    bool init(LevelEditorLayer* editor, std::vector<Piece> const& pieces, float seconds) {
        if (!CCNode::init()) return false;
        m_editor = editor;
        this->setID(NODE_ID);

        int cachedId = 0;
        CCSize size;
        std::vector<std::pair<int, CCSize>> sizes;
        m_pieces = seconds > 0.f ? humanOrder(pieces) : pieces;
        for (auto const& p : m_pieces) {
            if (p.id != cachedId) {
                auto found = std::find_if(sizes.begin(), sizes.end(), [&](auto const& e) { return e.first == p.id; });
                if (found == sizes.end()) {
                    sizes.emplace_back(p.id, measure(editor, p.id));
                    found = sizes.end() - 1;
                }
                cachedId = p.id;
                size = found->second;
            }
            if (size.width <= 0.f) return false;
            // key 25 (z order) fixes the layering, so objects can be placed in any order
            m_strings.push_back(fmt::format(
                "1,{},2,{:.3f},3,{:.3f},6,{:.2f},128,{:.4f},129,{:.4f},21,1011,41,1,43,{},20,{},24,5,25,{},121,1,64,1,67,1;",
                p.id, p.pos.x, p.pos.y, p.angle * 57.29578f, p.w / size.width, p.h / size.height,
                toHsv(p.r, p.g, p.b), p.layer, p.z));
        }

        m_placed = CCArray::create();
        m_cursor = CCDrawNode::create();
        m_cursor->setBlendFunc({ GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA });
        editor->m_objectLayer->addChild(m_cursor, 10000);

        m_menu = CCMenu::create();
        auto win = CCDirector::get()->getWinSize();
        m_menu->setPosition({ win.width / 2.f, win.height - 60.f });
        auto skip = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Skip"), this, menu_selector(Builder::onSkip));
        auto cancel = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Cancel"), this, menu_selector(Builder::onCancel));
        skip->setPosition({ -55.f, 0.f });
        cancel->setPosition({ 55.f, 0.f });
        m_menu->addChild(skip);
        m_menu->addChild(cancel);
        m_label = CCLabelBMFont::create("", "bigFont.fnt");
        m_label->setScale(.4f);
        m_label->setPosition({ 0.f, -25.f });
        m_menu->addChild(m_label);
        editor->m_editorUI->addChild(m_menu, 100);

        m_from = editor->m_objectLayer->convertToNodeSpace(win / 2);
        if (seconds > 0.f) schedule(seconds);
        return true;
    }

public:
    // places everything that is left and records one undo step for the whole picture
    void finish() {
        if (m_done) return;
        m_done = true;
        place(m_next, m_pieces.size());
        auto count = m_placed->count();
        if (count) m_editor->addToUndoList(UndoObject::createWithArray(m_placed, UndoCommand::Paste), false);
        Notification::create(fmt::format("Image done: {} objects", count), NotificationIcon::Success)->show();
        this->close();
    }

    // seconds = 0 places everything at once
    static bool start(LevelEditorLayer* editor, std::vector<Piece> const& pieces, float seconds) {
        auto node = new Builder;
        if (!node->init(editor, pieces, seconds)) {
            delete node;
            return false;
        }
        node->autorelease();
        editor->addChild(node);
        if (seconds > 0.f) node->scheduleUpdate();
        else node->finish();
        return true;
    }

    static Builder* active(LevelEditorLayer* editor) {
        return static_cast<Builder*>(editor->getChildByID(NODE_ID));
    }
};
}
