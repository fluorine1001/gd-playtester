#include "UiDump.hpp"
#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <map>
#include <set>

using namespace geode::prelude;

namespace {
// What the game calls its pictures. Several frames can be cut from one texture.
struct Names {
    std::map<CCTexture2D*, std::string> textures;
    std::map<std::tuple<CCTexture2D*, float, float, float, float>, std::string> frames;

    Names() {
        for (auto [name, texture] : CCDictionaryExt<std::string, CCTexture2D*>(CCTextureCache::sharedTextureCache()->m_pTextures))
            textures[texture] = std::filesystem::path(std::string(name)).filename().string(); // without folders of the user
        for (auto [name, frame] : CCDictionaryExt<std::string, CCSpriteFrame*>(CCSpriteFrameCache::sharedSpriteFrameCache()->m_pSpriteFrames)) {
            auto const& r = frame->getRect();
            frames[{frame->getTexture(), r.origin.x, r.origin.y, r.size.width, r.size.height}] = name;
        }
    }
};

matjson::Value pair(float a, float b) {
    auto v = matjson::Value::array();
    v.push(a); v.push(b);
    return v;
}

matjson::Value describe(CCNode* node, Names const& names) {
    auto v = matjson::Value::object();
    v["class"] = std::string(geode::cocos::getObjectName(node));
    if (auto id = std::string(node->getID()); !id.empty()) v["id"] = id;
    v["at"] = pair(node->getPositionX(), node->getPositionY());
    v["size"] = pair(node->getContentSize().width, node->getContentSize().height);
    v["scale"] = pair(node->getScaleX(), node->getScaleY());
    v["anchor"] = node->isIgnoreAnchorPointForPosition() ? pair(0, 0) : pair(node->getAnchorPoint().x, node->getAnchorPoint().y);
    v["z"] = node->getZOrder();
    if (node->getRotation() != 0) v["turn"] = node->getRotation();
    if (!node->isVisible()) v["hidden"] = true;
    if (auto label = typeinfo_cast<CCLabelBMFont*>(node)) {
        v["text"] = std::string(label->getString());
        v["font"] = std::filesystem::path(std::string(label->getFntFile())).filename().string();
    } else if (auto sprite = typeinfo_cast<CCSprite*>(node); sprite && sprite->getTexture()) {
        auto const& r = sprite->getTextureRect();
        auto frame = names.frames.find({sprite->getTexture(), r.origin.x, r.origin.y, r.size.width, r.size.height});
        auto texture = names.textures.find(sprite->getTexture());
        if (frame != names.frames.end()) v["frame"] = frame->second;
        else if (texture != names.textures.end()) v["texture"] = texture->second;
        if (sprite->isFlipX()) v["flipX"] = true;
        if (sprite->isFlipY()) v["flipY"] = true;
    }
    if (auto rgba = typeinfo_cast<CCRGBAProtocol*>(node)) {
        auto c = rgba->getColor();
        if (c.r != 255 || c.g != 255 || c.b != 255) v["color"] = fmt::format("{:02x}{:02x}{:02x}", c.r, c.g, c.b);
        if (rgba->getOpacity() != 255) v["opacity"] = (int)rgba->getOpacity();
    }
    if (typeinfo_cast<CCLabelBMFont*>(node)) return v; // its letters are of no interest
    if (node->getChildrenCount()) {
        auto children = matjson::Value::array();
        for (auto child : CCArrayExt<CCNode*>(node->getChildren())) children.push(describe(child, names));
        v["children"] = children;
    }
    return v;
}

void write(CCNode* screen, std::string const& name) {
    const Names names;
    const auto size = CCDirector::get()->getWinSize();
    auto file = matjson::Value::object();
    file["game"] = GEODE_COMP_GD_VERSION;
    file["screen"] = pair(size.width, size.height);
    file["tree"] = describe(screen, names);
    auto frames = matjson::Value::object();
    for (auto [frame, picture] : CCDictionaryExt<std::string, CCSpriteFrame*>(CCSpriteFrameCache::sharedSpriteFrameCache()->m_pSpriteFrames))
        frames[std::string(frame)] = pair(picture->getOriginalSize().width, picture->getOriginalSize().height);
    file["frames"] = frames;
    auto objects = matjson::Value::object(); // which picture belongs to which object
    for (int id = 1; id < 5000; ++id)
        if (auto frame = ObjectToolbox::sharedState()->intKeyToFrame(id); frame && *frame) objects[std::to_string(id)] = std::string(frame);
    file["objects"] = objects;

    const auto folder = Mod::get()->getSaveDir() / "ui";
    (void)utils::file::createDirectoryAll(folder);
    if (utils::file::writeString(folder / (name + ".json"), file.dump(matjson::NO_INDENTATION)).isOk())
        Notification::create("Playtester: saved " + name + ".json", NotificationIcon::Success)->show();
    else Notification::create("Playtester: could not save the screen", NotificationIcon::Error)->show();
}
} // namespace

void dumpUi(CCNode* screen, char const* name) {
    static std::set<std::string> done; // once per start of the game
    if (!Mod::get()->getSettingValue<bool>("save-ui") || !done.insert(name).second) return;
    queueInMainThread([screen = Ref(screen), name = std::string(name)] { write(screen, name); }); // when it is complete
}

class $modify(PlaytesterEditor, EditorUI) {
    bool init(LevelEditorLayer* layer) {
        if (!EditorUI::init(layer)) return false;
        dumpUi(this, "game-editor");
        return true;
    }
};
