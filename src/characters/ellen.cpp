#include "character.h"

namespace zzz {
namespace {

std::vector<MaterialRule> makeCommonFaceRules()
{
    return {
        {"颜", ZzzKind::face, 0, 0.55f, false, false, true},
        {"颜2", ZzzKind::face, 0, 0.0f, false, false, false},
        {"目", ZzzKind::eye, 0, 0.0f, false, false, false},
        {"白目", ZzzKind::eye, 0, 0.0f, false, false, false},
        {"目光", ZzzKind::eye, 0, 0.0f, false, false, false},
        {"目影", ZzzKind::eyeDetail, 0, 0.0f, false, false, false},
        {"睫", ZzzKind::eyeDetail, 0, 0.0f, false, false, false},
        {"眉", ZzzKind::eyeDetail, 0, 0.0f, false, false, false},
        {"口舌", ZzzKind::eyeDetail, 0, 0.0f, false, false, false},
        {"齿", ZzzKind::eyeDetail, 0, 0.0f, false, false, false},
        {"口线", ZzzKind::eyeDetail, 0, 0.0f, false, false, false},
        {"二重", ZzzKind::eyeDetail, 0, 0.0f, false, false, false},
        {"二重影", ZzzKind::eyeDetail, 0, 0.0f, false, false, false},
        {"髮+", ZzzKind::none, 0, 0.0f, true, true, false},
    };
}

std::vector<MaterialRule> makeSchoolMaterialRules()
{
    auto rules = makeCommonFaceRules();
    rules.push_back({"肌", ZzzKind::body, 0, 0.68f});
    rules.push_back({"尾", ZzzKind::body, 0, 0.95f});
    rules.push_back({"髮", ZzzKind::body, 1, 0.85f});
    rules.push_back({"袜", ZzzKind::body, 1, 0.90f});
    rules.push_back({"体2", ZzzKind::body, 1, 0.90f});
    rules.push_back({"体", ZzzKind::body, 2, 0.95f});
    return rules;
}

std::vector<MaterialRule> makeMaidMaterialRules()
{
    auto rules = makeCommonFaceRules();
    rules.push_back({"肌", ZzzKind::body, 0, 0.68f});
    rules.push_back({"体", ZzzKind::body, 0, 0.95f});
    rules.push_back({"带", ZzzKind::body, 0, 0.95f});
    rules.push_back({"尾", ZzzKind::body, 0, 0.95f});
    rules.push_back({"髮", ZzzKind::body, 1, 0.85f});
    rules.push_back({"头饰", ZzzKind::body, 1, 0.90f});
    rules.push_back({"足", ZzzKind::body, 1, 0.90f});
    return rules;
}

CharacterSpec buildEllenCharacter()
{
    CharacterSpec spec{};
    spec.id = "ellen";
    spec.displayNameUtf8 = "艾莲";
    spec.displayNameWide = L"艾莲";
    spec.windowTitle = L"ZZZ-Ellen-DesktopPet · Ellen Joe";
    spec.settingsTitle = L"艾莲 · 设置";
    spec.chatTitle = L"艾莲 · 对话";

    spec.profileDirName = "ellen";
    spec.seatedPropsGlb = "Props.glb";
    spec.watermelonHelmetGlb = "watermelon_helmet.glb";
    spec.faceLightmapFilename = "Female_Face_Lightmap.png";
    spec.metalMatcapFilename = "Eff_MatCap_019.png";

    spec.headNodeName = "頭";
    spec.cameraNodeName = "Classroom Motion Camera";
    spec.backrestNodeName = "Plywood backrest";
    spec.morphHostMeshName = "艾莲_mesh";
    spec.morphWeightsNodeName = "Ellen_Morph_Weights";
    spec.staticPropNodes = {"Chair_Static", "Plywood backrest"};
    spec.seatedOnlyNodes = {"White lollipop stick", "Cherry lollipop"};
    spec.classroomOnlyExactNodes = {"Classroom_Static"};
    spec.classroomOnlyPrefix = "Curtain_";

    spec.standingIdles = {
        {"campus", L"城市站立", VoiceTrigger::campus},
        {"relaxed", L"抱臂放松", VoiceTrigger::relaxed},
        {"thinking", L"托腮思考", VoiceTrigger::thinking},
        {"curious", L"抬手轻动", VoiceTrigger::curious},
    };
    spec.pickupClipName = "drag";
    spec.classroomTransitionClip = "classroom_transition";

    spec.canonicalMorphs = {"Blink", "A", "I", "U", "E", "O", "Seated_HipSeatFit", "Seated_SkirtFit"};
    spec.vrmMorphs = {"まばたき", "あ", "い", "う", "え", "お", "Breeze crest", "Breeze trough"};
    spec.altSeatedMorphs = {"", "", "", "", "", "", "Seated_MaidContact", "Seated_MaidSkirtFit"};
    // Goofy/dazed expression when wearing the watermelon helmet: soft troubled brows, softened blank eyes,
    // and a tiny bewildered open mouth showing her little shark teeth.
    spec.helmetUpperMorphs = {
        {"困る", 0.85f},
        {"上", 0.15f},
        {"眼角下", 0.70f},
        {"びっくり右", 0.55f},
        {"びっくり左", 0.55f},
    };
    spec.helmetMouthMorphs = {
        {"▲", 0.58f},
        {"口横狭め", 0.70f},
        {"口角下げ", 0.18f},
    };

    OutfitSpec school{};
    school.id = "school";
    school.displayNameUtf8 = "校服";
    school.menuLabel = L"校服";
    school.glbFilename = "School.glb";
    school.stockingMaterial = "袜";
    school.seatedRibbonMaterial = "";
    school.materialRules = makeSchoolMaterialRules();
    school.springPickupMargin = 0.02f;
    school.bodyMaps = {{
        {"EllenOnCampus_Body_1_N.png", "EllenOnCampus_Body_1_M.png", "EllenOnCampus_Body_1_A.png", true},
        {"EllenOnCampus_Body_2_N.png", "EllenOnCampus_Body_2_M.png", "EllenOnCampus_Body_2_A.png", false},
        {"EllenOnCampus_Body_3_N.png", "EllenOnCampus_Body_3_M.png", "EllenOnCampus_Body_3_A.png", true},
    }};

    OutfitSpec maid{};
    maid.id = "maid";
    maid.displayNameUtf8 = "女仆装";
    maid.menuLabel = L"女仆装";
    maid.glbFilename = "Maid.glb";
    maid.stockingMaterial = "足";
    maid.stockingShaderVariant = 1.0f;
    maid.seatedRibbonMaterial = "Studio 带";
    maid.helmetHiddenMaterial = "头饰";
    maid.materialRules = makeMaidMaterialRules();
    maid.springPickupMargin = 0.045f;
    maid.rearSkirtWeights = {
        {"Skirt_07", 1.0f},
        {"Skirt_08", 1.0f},
        {"Skirt_06", 0.85f},
        {"Skirt_09", 0.85f},
        {"Skirt_05", 0.58f},
        {"Skirt_10", 0.58f},
    };
    maid.bodyMaps = {{
        {"Ellen_Body_Map1_N.png", "Ellen_Body_Map1_M.png", "Ellen_Body_Map1_A.png", true},
        {"Ellen_Body_Map2_N.png", "Ellen_Body_Map2_M.png", "Ellen_Body_Map2_A.png", false},
        {"", "", "", false},
    }};

    spec.outfits = {std::move(school), std::move(maid)};
    spec.defaultOutfitIndex = 0;
    return spec;
}

} // namespace

const CharacterSpec& ellenCharacter()
{
    static const CharacterSpec spec = buildEllenCharacter();
    return spec;
}

} // namespace zzz
