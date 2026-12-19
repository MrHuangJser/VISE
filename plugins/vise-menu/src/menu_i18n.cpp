#include "menu_i18n.hpp"
#include "ped_catalog_data.hpp"
#include "wardrobe_catalog_data.hpp"
#include <charconv>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace vise_menu {

namespace {

#ifdef _WIN32
void i18n_module_anchor() noexcept {}

std::filesystem::path query_self_module_dir() {
    HMODULE self_mod = nullptr;
    if (::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&i18n_module_anchor),
            &self_mod) == 0 ||
        self_mod == nullptr) {
        return {};
    }
    std::wstring buf(512u, L'\0');
    for (;;) {
        const DWORD copied = ::GetModuleFileNameW(self_mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (copied == 0u) {
            return {};
        }
        if (copied < buf.size() - 1u) {
            buf.resize(copied);
            return std::filesystem::path(std::move(buf)).parent_path();
        }
        if (buf.size() >= 32768u) {
            return {};
        }
        buf.resize(buf.size() * 2u);
    }
}
#endif

bool is_safe_locale_file(const std::filesystem::path& p) noexcept {
    if (p.empty()) {
        return false;
    }
    for (const auto& part : p) {
        if (part == L"..") {
            return false;
        }
    }
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    if (ec || std::filesystem::is_symlink(st) || !std::filesystem::is_regular_file(st)) {
        return false;
    }
    const auto sz = std::filesystem::file_size(p, ec);
    return !ec && sz > 0u && sz <= kMaxLocaleFileBytes;
}

bool ensure_locales_dir(const std::filesystem::path& dir) {
    if (dir.empty()) {
        return false;
    }
    for (const auto& part : dir) {
        if (part == L"..") {
            return false;
        }
    }
    std::error_code ec;
    auto st = std::filesystem::symlink_status(dir, ec);
    if (st.type() == std::filesystem::file_type::not_found) {
        std::filesystem::create_directories(dir, ec);
        st = std::filesystem::symlink_status(dir, ec);
    }
    return !ec && std::filesystem::is_directory(st);
}

int hex_digit_value(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool parse_hex4(std::string_view s, std::size_t pos, std::uint32_t& out) noexcept {
    if (pos + 4u > s.size()) {
        return false;
    }
    std::uint32_t val = 0u;
    for (std::size_t i = 0u; i < 4u; ++i) {
        const int d = hex_digit_value(s[pos + i]);
        if (d < 0) {
            return false;
        }
        val = (val << 4u) | static_cast<std::uint32_t>(d);
    }
    out = val;
    return true;
}

void skip_ws(std::string_view s, std::size_t& pos) noexcept {
    while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) {
        ++pos;
    }
}

bool parse_json_utf8_string(std::string_view s, std::size_t& pos, std::string& out) {
    if (pos >= s.size() || s[pos] != '"') {
        return false;
    }
    ++pos;
    std::string res;
    while (pos < s.size()) {
        const char ch = s[pos++];
        if (ch == '"') {
            if (!is_valid_utf8(res)) {
                return false;
            }
            out = std::move(res);
            return true;
        }
        if (static_cast<unsigned char>(ch) < 0x20u) {
            return false;
        }
        if (ch == '\\') {
            if (pos >= s.size()) {
                return false;
            }
            const char esc = s[pos++];
            switch (esc) {
                case '"':  res.push_back('"');  break;
                case '\\': res.push_back('\\'); break;
                case '/':  res.push_back('/');  break;
                case 'b':  res.push_back('\b'); break;
                case 'f':  res.push_back('\f'); break;
                case 'n':  res.push_back('\n'); break;
                case 'r':  res.push_back('\r'); break;
                case 't':  res.push_back('\t'); break;
                case 'u': {
                    std::uint32_t u1 = 0u;
                    if (!parse_hex4(s, pos, u1)) {
                        return false;
                    }
                    pos += 4u;
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        if (pos + 6u > s.size() || s[pos] != '\\' || s[pos + 1u] != 'u') {
                            return false;
                        }
                        std::uint32_t u2 = 0u;
                        if (!parse_hex4(s, pos + 2u, u2) || u2 < 0xDC00u || u2 > 0xDFFFu) {
                            return false;
                        }
                        pos += 6u;
                        const std::uint32_t cp =
                            0x10000u + (((u1 - 0xD800u) << 10u) | (u2 - 0xDC00u));
                        append_utf8_codepoint(res, cp);
                    } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                        return false;
                    } else {
                        append_utf8_codepoint(res, u1);
                    }
                    break;
                }
                default:
                    return false;
            }
        } else {
            res.push_back(ch);
        }
    }
    return false;
}

bool skip_json_value(std::string_view s, std::size_t& pos) {
    skip_ws(s, pos);
    if (pos >= s.size()) {
        return false;
    }
    const char ch = s[pos];
    if (ch == '"') {
        std::string ignored;
        return parse_json_utf8_string(s, pos, ignored);
    }
    if (ch == '{' || ch == '[') {
        const char open_c = ch;
        const char close_c = (ch == '{') ? '}' : ']';
        int depth = 0;
        bool in_str = false;
        while (pos < s.size()) {
            const char c = s[pos++];
            if (in_str) {
                if (c == '\\') {
                    if (pos >= s.size()) return false;
                    ++pos;
                } else if (c == '"') {
                    in_str = false;
                }
            } else {
                if (c == '"') {
                    in_str = true;
                } else if (c == open_c) {
                    ++depth;
                } else if (c == close_c) {
                    --depth;
                    if (depth == 0) {
                        return true;
                    }
                }
            }
        }
        return false;
    }
    while (pos < s.size() && s[pos] != ',' && s[pos] != '}' && s[pos] != ']' &&
           !std::isspace(static_cast<unsigned char>(s[pos]))) {
        ++pos;
    }
    return true;
}

std::string default_display_name_for_code(std::string_view code) {
    if (code == "en")    return "English";
    if (code == "zh-CN") return "简体中文";
    if (code == "zh-TW") return "繁體中文";
    if (code == "ja")    return "日本語";
    if (code == "ko")    return "한국어";
    if (code == "fr")    return "Français";
    if (code == "de")    return "Deutsch";
    if (code == "es")    return "Español";
    if (code == "ru")    return "Русский";
    if (code == "pt-BR") return "Português (BR)";
    if (code == "it")    return "Italiano";
    if (code == "pl")    return "Polski";
    if (code == "tr")    return "Türkçe";
    return std::string(code);
}

// Built-in Simplified Chinese (zh-CN) translations for vise-menu.
// Preserve internal IDs, search aliases and user-entered data independently of display text.
const std::unordered_map<std::string_view, std::string_view>& builtin_zh_cn_table() {
    static const std::unordered_map<std::string_view, std::string_view> kTable = {
        {"wardrobe.word.T-Shirt", "T 恤"},
        {"wardrobe.word.Cap", "鸭舌帽"},
        {"wardrobe.word.Shades", "墨镜"},
        {"wardrobe.word.Tank", "背心"},
        {"wardrobe.word.Shorts", "短裤"},
        {"wardrobe.word.Top", "上衣"},
        {"wardrobe.word.Shirt", "衬衫"},
        {"wardrobe.word.Jacket", "夹克"},
        {"wardrobe.word.Jeans", "牛仔裤"},
        {"wardrobe.word.Tops", "上衣"},
        {"wardrobe.word.Outline", "线稿"},
        {"wardrobe.word.Sweatshirt", "卫衣"},
        {"wardrobe.word.Shaded", "阴影版"},
        {"wardrobe.word.Colored", "彩色版"},
        {"wardrobe.word.Hoodie", "连帽衫"},
        {"wardrobe.word.Sandals", "凉鞋"},
        {"wardrobe.word.Boots", "靴子"},
        {"wardrobe.word.Pants", "长裤"},
        {"wardrobe.word.Cargos", "工装裤"},
        {"wardrobe.word.Shoes", "鞋子"},
        {"wardrobe.word.Dress", "连衣裙"},
        {"wardrobe.word.Jersey", "球衣"},
        {"wardrobe.word.Hat", "帽子"},
        {"wardrobe.word.Flip Flops", "人字拖"},
        {"wardrobe.word.Skirt", "半身裙"},
        {"wardrobe.word.Slides", "拖鞋"},
        {"wardrobe.word.Mask", "面具"},
        {"wardrobe.word.Helmet", "头盔"},
        {"wardrobe.word.Bracelet", "手链"},
        {"wardrobe.word.Blazer", "西装外套"},
        {"wardrobe.word.Bra", "文胸"},
        {"wardrobe.word.Joggers", "慢跑裤"},
        {"wardrobe.word.Cutoffs", "毛边短裤"},
        {"wardrobe.word.Bottoms", "下装"},
        {"wardrobe.word.Swimsuit", "泳装"},
        {"wardrobe.word.Sneakers", "运动鞋"},
        {"wardrobe.word.Bandana", "头巾"},
        {"wardrobe.word.Aviators", "飞行员墨镜"},
        {"wardrobe.word.Set", "套装"},
        {"wardrobe.word.Leggings", "紧身裤"},
        {"wardrobe.word.Trainers", "训练鞋"},
        {"wardrobe.word.Watch", "手表"},
        {"wardrobe.word.Runners", "跑鞋"},
        {"wardrobe.word.Slip-Ons", "一脚蹬"},
        {"wardrobe.word.Stilettos", "细高跟鞋"},
        {"wardrobe.word.Bodysuit", "连体衣"},
        {"wardrobe.word.Windbreaker", "防风外套"},
        {"wardrobe.word.Beanie", "针织帽"},
        {"wardrobe.word.Gaiter", "脖套"},
        {"wardrobe.word.Black", "黑色"},
        {"wardrobe.word.White", "白色"},
        {"wardrobe.word.Light Gray Heather Melange", "浅麻灰"},
        {"wardrobe.word.Black & White", "黑白配色"},
        {"wardrobe.word.Silver", "银色"},
        {"wardrobe.word.Faded Black", "褪色黑"},
        {"wardrobe.word.White & Black", "白黑配色"},
        {"wardrobe.word.Leopard Print", "豹纹"},
        {"wardrobe.word.Midnight Blue", "午夜蓝"},
        {"wardrobe.word.Gold", "金色"},
        {"wardrobe.word.Ivory", "象牙白"},
        {"wardrobe.word.White Heather Melange", "麻白"},
        {"wardrobe.word.Cream", "奶油色"},
        {"wardrobe.word.Medium Faded Indigo", "中度水洗靛蓝"},
        {"wardrobe.word.Red", "红色"},
        {"wardrobe.word.Light Yellow", "浅黄"},
        {"wardrobe.word.Burgundy", "酒红"},
        {"wardrobe.word.Earthy Green", "土绿"},
        {"wardrobe.word.Black Leather", "黑色皮革"},
        {"wardrobe.word.Dark Faded Indigo", "深水洗靛蓝"},
        {"wardrobe.word.Light Faded Indigo", "浅水洗靛蓝"},
        {"wardrobe.word.Gray Heather Melange", "麻灰"},
        {"wardrobe.word.Olive", "橄榄绿"},
        {"wardrobe.word.White & Red", "白红配色"},
        {"wardrobe.word.Blue", "蓝色"},
        {"wardrobe.word.Classic Blue", "经典蓝"},
        {"wardrobe.word.Dark Faded Black", "深水洗黑"},
        {"wardrobe.word.Light Blue", "浅蓝"},
        {"wardrobe.word.Medium Sand Wash", "中度砂洗"},
        {"wardrobe.word.Pale Blue", "淡蓝"},
        {"wardrobe.word.Coral", "珊瑚色"},
        {"wardrobe.word.Gray Camo", "灰色迷彩"},
        {"wardrobe.word.Raw Indigo", "原色靛蓝"},
        {"wardrobe.word.Deep Gray", "深灰"},
        {"wardrobe.word.Navy", "藏青"},
        {"wardrobe.word.Black Space Dye Melange", "黑色段染"},
        {"wardrobe.word.Red & White", "红白配色"},
        {"wardrobe.word.Black Overdye", "套染黑"},
        {"wardrobe.word.Stained White", "做旧白"},
        {"wardrobe.word.Taupe", "灰褐色"},
        {"wardrobe.word.Dark Gray", "深灰"},
        {"wardrobe.word.Light Pink", "浅粉色"},
        {"wardrobe.word.Bright Teal", "亮蓝绿"},
        {"wardrobe.word.Sandstone", "砂岩色"},
        {"wardrobe.word.Fuchsia", "玫红"},
        {"wardrobe.word.Baby Blue", "婴儿蓝"},
        {"wardrobe.word.Leafy Camo", "树叶迷彩"},
        {"wardrobe.word.Brown", "棕色"},
        {"wardrobe.word.Black & Gold", "黑金配色"},
        {"wardrobe.word.Tan", "黄褐色"},
        {"wardrobe.word.Off-White", "米白"},
        {"wardrobe.word.Dark Brown", "深棕"},
        {"wardrobe.word.Yellow", "黄色"},
        {"wardrobe.word.Aquamarine", "海蓝宝石色"},
        {"wardrobe.word.Medium Bleach Wash", "中度漂洗"},
        {"wardrobe.word.Red & Black", "红黑配色"},
        {"wardrobe.word.Black & Yellow", "黑黄配色"},
        {"wardrobe.word.Gold & Diamond", "黄金配钻"},
        {"wardrobe.word.Black & Gray", "黑灰配色"},
        {"wardrobe.word.Forest Green", "森林绿"},
        {"wardrobe.word.Dark Blue", "深蓝"},
        {"wardrobe.word.Green", "绿色"},
        {"wardrobe.word.Gray", "灰色"},
        {"wardrobe.word.Purple", "紫色"},
        {"wardrobe.word.Orange", "橙色"},
        {"wardrobe.word.Pink", "粉色"},
        {"wardrobe.word.Vibrant Red", "鲜红"},
        {"wardrobe.word.Bright Green", "亮绿"},
        {"wardrobe.word.Powder Blue", "粉蓝"},
        {"wardrobe.word.Teal", "蓝绿色"},
        {"wardrobe.word.Beige", "米色"},
        {"wardrobe.word.Light Gray", "浅灰"},
        {"wardrobe.word.Dark Green", "深绿"},
        {"wardrobe.word.Navy Blue", "海军蓝"},
        {"RB+Left", "RB+左"}, {"LB+Left", "LB+左"}, {"LB+Right", "LB+右"},
        {"R1+Left", "R1+左"}, {"L1+Left", "L1+左"}, {"L1+Right", "L1+右"}, {"R1+Cross", "R1+叉键"},
#include "menu_zh_extra.inl"
#include "menu_zh_props.inl"
        // Wardrobe, model selection, badges, prompts and help text.
        {"Model Changer (NPCs & Peds)", "切换模型（人物与动物）"},
        {"2,319 categorized named peds (including Animals, Police, Gangs, Story), Become Nearest NPC, and safe Jason/Lucia restore.", "分类浏览 2,319 个模型，涵盖动物、警察、帮派成员和剧情角色。可变为最近的 NPC，也可切换回杰森或露西娅。"},
        {"Character Customizer & Wardrobe", "角色外观与衣柜"},
        {"6,311 named clothing, hair & body items across 43 categories, NPC outfit copy, snapshots, moods, and grooming.", "可在 43 个分类中挑选 6,311 件服饰、发型和身体装饰，还能复制 NPC 穿搭、保存造型、调整表情和仪容。"},
        {"Become Nearest NPC (1-Click)", "一键变为最近的 NPC"},
        {"Crash-free morph into the nearest world NPC's model and copies their outfit.", "切换为距离最近的 NPC 模型，同时复制其穿搭。"},
        {"MORPH", "变身"},
        {"Copy Outfit from Nearest NPC", "复制最近 NPC 的服装"},
        {"Copies the nearest NPC's outfit onto your current ped without changing models.", "仅复制距离最近的 NPC 的穿搭，不改变当前角色模型。"},
        {"COPY", "复制"},
        {"Clean All (Blood/Dirt/Wet/Sweat)", "一键清洁并擦干"},
        {"Clears blood damage, outfit dirt, body/hair wetness, and sweat in one click.", "清除血迹、衣物污渍和汗水，并擦干身体与头发。"},
        {"CLEAN", "清洁"},
        {"Restore Jason", "切换回杰森"},
        {"1-click safe recovery back to Jason protagonist ped.", "恢复杰森的主角模型。"},
        {"JASON", "杰森"},
        {"Restore Lucia", "切换回露西娅"},
        {"1-click safe recovery back to Lucia protagonist ped.", "恢复露西娅的主角模型。"},
        {"LUCIA", "露西娅"},
        {"Quick Picks (Popular & Animals)", "热门角色与动物"},
        {"1-click favorites: Bullfrog, Toad, Alligator, Sharks, Orca, Dolphin, Vice City Police, SWAT, Firefighter & EMT.", "一键切换为牛蛙、蟾蜍、短吻鳄、鲨鱼、虎鲸、海豚、罪城警员、特警、消防员或急救员。"},
        {"Nearby NPCs (Refresh)", "附近的 NPC（刷新）"},
        {"Search All 2,300+ Peds", "搜索全部模型（2,300 多个）"},
        {"PED CATEGORIES (9)", "模型分类（9 类）"},
        {"Live Loaded Ped Models (CModelInfo)", "已加载的模型（CModelInfo）"},
        {"Custom Name / 0xHash", "自定义名称或哈希值"},
        {"Enter any ped model name (MM3-64) or 64-bit 0xHash, then press Enter to morph.", "输入模型名称（MM3-64）或以 0x 开头的 64 位哈希值，按回车切换模型。"},
        {"PED MODEL", "角色模型"},
        {"Show Unshipped / Unavailable Models", "显示未发布或不可用的模型"},
        {"Ped Catalog: Showing all entries", "模型目录：显示全部条目"},
        {"Ped Catalog: Hiding unshipped entries", "模型目录：已隐藏未发布的条目"},
        {"Unhides and switches cleanly back to your saved original protagonist ped.", "取消隐藏并切换回之前保存的主角模型。"},
        {"RESTORE", "恢复"},
        {"Filter Quick Picks (/ or Ctrl+F)", "筛选精选模型（/ 或 Ctrl+F）"},
        {"Filter curated animals, police, SWAT, firefighter & paramedic favorites.", "筛选精选动物、警员、特警、消防员和急救员。"},
        {"Search All 2,300+ Peds (/ or Ctrl+F)", "搜索全部模型（/ 或 Ctrl+F）"},
        {"Type any ped or animal name (e.g. shark, gator, frog, dog, cop, lucia) to filter instantly.", "输入人物或动物名称进行筛选，例如 shark、frog、cop 或 lucia。"},
        {"Ped", "行人"},
        {"VALID", "可用"},
        {"N/A", "不可用"},
        {"Invalid ped category (Press Back)", "模型分类无效（请返回）"},
        {"Press Back to return to Model Changer.", "按返回键回到模型切换页面。"},
        {"Type a name fragment to filter this ped category.", "输入部分名称即可筛选此分类中的模型。"},
        {"Refresh Nearby NPCs", "刷新附近的 NPC"},
        {"REFRESH", "刷新"},
        {"No nearby NPCs found (Select Refresh)", "未找到附近的 NPC（请选择刷新）"},
        {"Press Enter to scan nearby world peds around you.", "按回车搜索周围的 NPC。"},
        {"NPC entry expired (Refresh Nearby NPCs)", "该 NPC 已失效（请刷新列表）"},
        {"Press Back and refresh the Nearby NPCs list.", "返回附近的 NPC 列表并刷新。"},
        {"Model Name", "模型名称"},
        {"MM3-64 Hash", "MM3-64 哈希值"},
        {"Distance & Health", "距离与生命值"},
        {"Become This NPC", "变为此 NPC"},
        {"Become This NPC (Model Only)", "变为此 NPC（仅模型）"},
        {"MODEL", "模型"},
        {"Copy Outfit from This NPC", "复制此 NPC 的穿搭"},
        {"Copies this NPC's outfit collection onto your current character.", "将此 NPC 的穿搭复制到当前角色。"},
        {"OUTFIT", "穿搭"},
        {"Teleport To NPC", "传送至 NPC 身后"},
        {"TP", "传送"},
        {"Bring NPC Here", "将 NPC 带到身边"},
        {"BRING", "带来"},
        {"Heal NPC", "治疗 NPC"},
        {"HEAL", "治疗"},
        {"Spawn Copy as Bodyguard", "复制为保镖"},
        {"GUARD", "保镖"},
        {"Delete NPC", "删除 NPC"},
        {"DEL", "删除"},
        {"Filter Verified Ped Models (/ or Ctrl+F)", "筛选已验证的模型（/ 或 Ctrl+F）"},
        {"Type to filter protagonists and wildlife ped models.", "输入文字筛选主角和野生动物模型。"},
        {"Refresh Live Ped Models (CModelInfo)", "刷新已加载的模型（CModelInfo）"},
        {"Filter Live Ped Models (/ or Ctrl+F)", "筛选已加载的模型（/ 或 Ctrl+F）"},
        {"Type a name or 0xHash fragment to filter live CModelInfo ped models.", "输入部分名称或十六进制哈希值，筛选当前载入的模型。"},
        {"No live ped models scanned yet (Select Refresh)", "尚未扫描已加载的模型（请选择刷新）"},
        {"Press Enter to scan CModelInfo for loaded ped models.", "按回车扫描当前载入的角色模型。"},
        {"KNOWN", "已识别"},
        {"LIVE", "已加载"},
        {"NAMED WARDROBE (6,311 ITEMS)", "衣柜目录（6,311 项）"},
        {"Clothing Categories (31)", "服装分类（31 类）"},
        {"T-Shirts, Shirts, Hoodies, Jackets, Vests, Pants, Shorts, Dresses, Shoes, Hats, Helmets, Masks, Glasses, Watches, Bags, Armor & Outfits.", "浏览上衣、外套、裤装、裙装、鞋帽、眼镜、手表、背包、防具和套装等。"},
        {"31 cats", "31 类"},
        {"Hair & Body Categories (12)", "发型与身体装饰（12 类）"},
        {"Hairstyles, Hair Color, Facial Hair, Eyebrows, Makeup, Nails, Tattoos, Piercings & Earrings, Grills, Chest Hair.", "浏览发型、发色、胡须、眉毛、妆容、美甲、纹身、穿孔饰品、牙饰和胸毛。"},
        {"12 cats", "12 类"},
        {"Search All Wardrobe Items", "搜索全部衣柜物品"},
        {"Search all 6,311 named clothing & cosmetic items via / - Enter to equip (auto-unlocks if unowned), Right/F7 to unequip.", "按 / 搜索 6,311 件服饰和装饰。回车穿戴，未拥有的物品将自动解锁。按右方向键或 F7 卸下。"},
        {"ALL", "全部"},
        {"Show All Genders", "显示所有性别的物品"},
        {"OFF filters automatically to current protagonist (Jason = Male/Unisex, Lucia = Female/Unisex). Turn ON to browse all items.", "关闭时按当前主角筛选：杰森显示男款和通用款，露西娅显示女款和通用款。开启后显示全部。"},
        {"Wardrobe: Showing all genders", "衣柜：显示所有性别的物品"},
        {"Wardrobe: Auto-filtered to current protagonist", "衣柜：已按当前主角筛选"},
        {"Refresh Wardrobe Inventory", "刷新衣柜"},
        {"Reloads live owned & worn [WORN]/[OWNED] tags from your character's inventory.", "从当前角色的物品栏更新“已穿戴”和“已拥有”标记。"},
        {"SYNC", "同步"},
        {"RANDOMIZE OUTFIT", "随机穿搭"},
        {"Randomize Outfit", "随机搭配全身服饰"},
        {"ROLL", "随机"},
        {"Randomize Slot", "随机更换单个部位"},
        {"Left/Right picks a slot, Enter rerolls just that slot (never the worn item or the last pick).", "按左右方向键选择部位，回车随机更换。会跳过当前穿戴和上次抽到的物品。"},
        {"Copies the nearest NPC's outfit collection onto your player ped.", "将距离最近的 NPC 的穿搭复制到当前角色。"},
        {"Save Current Outfit Snapshot", "保存当前穿搭快照"},
        {"Captures your current ped outfit into a persistent outfit collection snapshot.", "保存当前造型，以后可随时恢复。"},
        {"SAVED", "已保存"},
        {"SAVE", "保存"},
        {"Restore Saved Snapshot", "恢复穿搭快照"},
        {"Re-applies your previously saved outfit snapshot onto the player ped.", "重新穿上上次保存的整套服饰。"},
        {"READY", "可恢复"},
        {"NONE", "暂无"},
        {"Reset Default Protagonist Outfit", "恢复主角默认穿搭"},
        {"Strip / Remove by Slot Tag", "按部位卸下服饰"},
        {"Remove clothing items by slot tag (Hat, Glasses, Mask, Shirt, Jacket, Pants, Shoes, Bag, Jewelry).", "按部位卸下帽子、眼镜、面具、上衣、外套、裤子、鞋、背包或首饰。"},
        {"Outfit Presets & Live Catalog Items", "穿搭预设与已加载物品"},
        {"Browse live COutfitManager presets, clothing items, and kits - Enter to equip, Right/F7/X to remove.", "浏览当前可用的预设、服饰和套件。回车穿戴，按右方向键、F7 或 X 卸下。"},
        {"Dirt Level", "衣物污渍"},
        {"Wetness Level", "身体湿度"},
        {"Hair Wetness", "头发湿度"},
        {"Sweat Level", "出汗程度"},
        {"Instantly clears blood, dirt, outfit/hair wetness, and sweat.", "清除血迹、污渍和汗水，并擦干衣物与头发。"},
        {"Facial Mood", "面部表情"},
        {"Knock Off Hat / Props", "打落帽子和配饰"},
        {"DROP", "打落"},
        {"Reset Props Visibility", "重新显示配饰"},
        {"SHOW", "显示"},
        {"Filter Clothing Categories (/ or Ctrl+F)", "筛选服装分类（/ 或 Ctrl+F）"},
        {"Type a clothing category name (e.g. Hoodie, Shoes, Hats, Glasses, Outfits).", "输入分类名称，例如连帽衫、鞋、帽子、眼镜或套装。"},
        {"Filter Hair & Body Categories (/ or Ctrl+F)", "筛选发型与身体装饰（/ 或 Ctrl+F）"},
        {"Type a category name (e.g. Hairstyles, Tattoos, Makeup, Piercings, Grills).", "输入分类名称，例如发型、纹身、妆容、穿孔饰品或牙饰。"},
        {"Invalid wardrobe category (Press Back)", "衣柜分类无效（请返回）"},
        {"Press Back to return to Wardrobe.", "按返回键回到衣柜。"},
        {"Type an item or color name to filter. Enter equips (auto-grants if unowned), Right/F7 unequips.", "输入物品名称或颜色筛选。回车穿戴并自动解锁，按右方向键或 F7 卸下。"},
        {"No items in this category for current protagonist", "此分类中没有适合当前主角的物品"},
        {"Toggle 'Show All Genders' ON above to view opposite-gender items.", "开启上方的“显示所有性别的物品”即可查看其他款式。"},
        {"[WORN]", "[已穿戴]"},
        {"[OWNED]", "[已拥有]"},
        {"Search All Wardrobe Items (/ or Ctrl+F)", "搜索全部衣柜物品（/ 或 Ctrl+F）"},
        {"Type any clothing, hair, tattoo, or color name - Enter to equip, Right/F7 to unequip.", "输入服装、发型、纹身或颜色名称。回车穿戴，按右方向键或 F7 卸下。"},
        {"Wardrobe", "衣柜"},
        {"Refresh Live Wardrobe Catalog", "刷新已加载的衣柜目录"},
        {"Scans live COutfitManager presets, clothing items, and kits for your current ped body type.", "扫描符合当前角色体型的穿搭预设、服饰和套件。"},
        {"Filter Presets & Items (/ or Ctrl+F)", "筛选预设与物品（/ 或 Ctrl+F）"},
        {"Type a name or 0xHash fragment to filter live wardrobe presets, kits, and items.", "输入部分名称或哈希值，筛选已加载的穿搭预设、套件和物品。"},
        {"Equip Custom Item / Kit (Name / 0xHash)", "穿戴自定义物品或套件（名称或哈希值）"},
        {"Enter a 32-bit JOAAT32 item/kit name or 0xHash and press Enter to equip it onto your outfit.", "输入物品或套件的名称或以 0x 开头的 32 位哈希值，按回车穿戴。"},
        {"ITEM/KIT", "物品或套件"},
        {"Invalid item name or 0xHash", "物品名称或哈希值无效"},
        {"Apply Custom Outfit Preset (Name / 0xHash)", "应用自定义穿搭预设（名称或哈希值）"},
        {"Enter a 32-bit JOAAT32 preset outfit name or 0xHash and press Enter to apply.", "输入预设名称或以 0x 开头的 32 位哈希值，按回车应用。"},
        {"PRESET", "预设"},
        {"Invalid preset name or 0xHash", "预设名称或哈希值无效"},
        {"No live presets scanned yet (Select Refresh)", "尚未扫描穿搭预设（请选择刷新）"},
        {"Press Enter to scan COutfitManager presets in live game RAM.", "按回车扫描当前加载的穿搭预设。"},
        {"No live catalog items scanned yet (Select Refresh)", "尚未扫描衣柜物品（请选择刷新）"},
        {"Press Enter to scan COutfitManager items & kits for your current ped body type.", "按回车扫描适合当前角色体型的物品和套件。"},
        {"KIT", "套件"},
        {"ITEM", "物品"},
        {"Crash-free morph into the closest world NPC via TLS task spawner + _CHANGE_PLAYER_TO_PED.", "切换为距离最近的 NPC。"},
        {"Scan nearby live NPCs in g_RawPedPool with distance & model hash - Become NPC or Copy Outfit.", "列出附近 NPC 的距离和模型哈希值，可变为该角色或复制其穿搭。"},
        {"Enumerate and morph into ANY loaded ped archetype (MI_TYPE_PED == 6) currently in game RAM.", "列出当前游戏中已载入的角色模型，选择后即可切换。"},
        {"When OFF, categories hide models that fail live IS_MODEL_A_PED checks. Turn ON to display every catalog entry.", "关闭时隐藏未通过游戏实时检查的模型；开启后显示全部模型。"},
        {"Rescans g_RawPedPool around the player, capturing distance, model hash, and health.", "重新搜索附近的 NPC，更新距离、模型及生命值信息。"},
        {"Scans CModelInfo (MI_TYPE_PED == 6) for every loaded ped archetype in RAM.", "扫描当前已载入的所有角色模型。"},
        {"Rerolls Hair, Hat, Glasses, Top, Jacket, Legs & Shoes from the catalog for the current gender filter, one item at a time. Skips locked slots, worn items and the last pick. Idea: Menyoo DX12 'Randomize Outfit (Full Reroll)'.", "按当前性别筛选条件，逐项随机搭配发型、帽子、眼镜、上衣、外套、下装和鞋。跳过锁定部位、已穿戴物品和上次抽到的款式。"},
        {"Player & Protagonists", "玩家与主角"},
        {"Story Characters", "剧情角色"},
        {"Police & Law", "警察与执法人员"},
        {"Gangs", "帮派成员"},
        {"Animals", "动物"},
        {"Ambient Male", "男性路人"},
        {"Ambient Female", "女性路人"},
        {"Service & Workers", "服务人员与工人"},
        {"Mission & Other", "任务角色与其他"},
        {"Restores Jason or Lucia's default outfit via _GET_DEFAULT_OUTFIT_COLLECTION_FOR_PERSCHAR.", "恢复杰森或露西娅的默认服饰。"},
        {"Adjusts outfit dirt intensity (0..100%) via PED::_SET_OUTFIT_DIRT_LEVEL.", "调整衣物的污渍程度（0～100%）。"},
        {"Adjusts outfit & ped wetness (0..100%) via _SET_OUTFIT_WETNESS_LEVEL + _SET_PED_WETNESS_AMOUNT.", "调整衣物和身体的湿度（0～100%）。"},
        {"Adjusts hair wetness (0..100%) via PED::_SET_PED_HAIR_WETNESS.", "调整头发湿度（0～100%）。"},
        {"Adjusts ped sweat intensity (0..100%) via PED::SET_PED_SWEAT.", "调整出汗程度（0～100%）。"},
        {"Cycles player facial expression via PED::_SET_PLAYER_FACIAL_MOOD / _CLEAR_PLAYER_FACIAL_MOOD.", "切换角色的面部表情。"},
        {"Knocks off headwear, glasses, and helmet via verified 6-cell PED::KNOCK_OFF_PED_PROP.", "打落角色的帽子、眼镜或头盔。"},
        {"Restores visibility of all worn ped props via PED::_RESET_ALL_PED_PROPS_VISIBILITY.", "重新显示所有已穿戴的配饰。"},
        {"T-Shirts & Tops", "T 恤与上衣"},
        {"Shirts", "衬衫"},
        {"Sweatshirts", "卫衣"},
        {"Hoodies", "连帽衫"},
        {"Jackets & Coats", "夹克与大衣"},
        {"Vests & Gilets", "马甲与背心"},
        {"Bras & Bikini Tops", "内衣与比基尼上装"},
        {"Bodysuits & Swimsuits", "连体衣与泳装"},
        {"Dresses & Jumpsuits", "连衣裙与连身裤"},
        {"Coveralls & Unitards", "工作连体服与紧身连体衣"},
        {"Pants", "长裤"},
        {"Shorts", "短裤"},
        {"Skirts", "半身裙"},
        {"Bikini Bottoms & Leggings", "比基尼下装与紧身裤"},
        {"Leggings", "打底裤"},
        {"Shoes", "鞋子"},
        {"Socks", "袜子"},
        {"Hats & Caps", "帽子"},
        {"Helmets", "头盔"},
        {"Masks", "面具"},
        {"Glasses", "眼镜"},
        {"Headphones & Earbuds", "耳机与耳塞"},
        {"Necklaces & Chains", "项链与链饰"},
        {"Watches", "手表"},
        {"Bracelets", "手链"},
        {"Rings", "戒指"},
        {"Gloves", "手套"},
        {"Bags", "包袋"},
        {"Body Armor", "防弹衣"},
        {"Outfits & Uniforms", "套装与制服"},
        {"Other", "其他"},
        {"Hairstyles", "发型"},
        {"Hair Color", "发色"},
        {"Facial Hair", "胡须"},
        {"Facial Hair & Brow Color", "胡须与眉毛颜色"},
        {"Eyebrows", "眉毛"},
        {"Makeup", "妆容"},
        {"Nails", "美甲"},
        {"Tattoos", "纹身"},
        {"Piercings & Earrings", "穿孔饰品与耳环"},
        {"Grills", "牙饰"},
        {"Chest Hair", "胸毛"},
        {"American Bullfrog", "美洲牛蛙"},
        {"ANIMAL", "动物"},
        {"Cane Toad", "甘蔗蟾蜍"},
        {"American Alligator", "美洲短吻鳄"},
        {"Two-Headed Alligator", "双头短吻鳄"},
        {"Mutated Crocodile", "变异鳄鱼"},
        {"Bull Shark", "牛鲨"},
        {"MARINE", "海洋动物"},
        {"Great Hammerhead Shark", "无沟双髻鲨"},
        {"Orca Whale", "虎鲸"},
        {"Florida Manatee", "佛罗里达海牛"},
        {"Common Dolphin", "普通海豚"},
        {"White-Tailed Deer", "白尾鹿"},
        {"WILDLIFE", "野生动物"},
        {"Nine-Banded Armadillo", "九带犰狳"},
        {"Green Iguana", "绿鬣蜥"},
        {"Northern Mockingbird", "北美嘲鸫"},
        {"BIRD", "鸟类"},
        {"Vice City Police Officer", "罪城警员"},
        {"POLICE", "警察"},
        {"Vice Beach Police (Female)", "罪城海滩女警"},
        {"Armored SWAT", "重装特警"},
        {"SWAT", "特警"},
        {"Park Ranger", "公园巡护员"},
        {"LAW", "执法人员"},
        {"Vice-Dale Firefighter", "消防员"},
        {"FIRE", "消防"},
        {"Paramedic / EMT", "急救员"},
        {"EMS", "急救"},
        {"Coast Guard Tactical", "海岸警卫队战术队员"},
        {"USCG", "海警"},
        {"Navy Pilot", "海军飞行员"},
        {"PILOT", "飞行员"},
        {"Automatically checks IS_MODEL_A_PED on live game; toggle ON to show all entries.", "游戏中会自动检查模型是否可用。开启后显示所有条目。"},
        {"Auto-filtered to Jason (Male/Any) when OFF.", "关闭时只显示杰森可用的男款和通用款。"},
        {"Show models marked unavailable by live IS_MODEL_A_PED validation.", "显示未通过游戏实时检查的模型。"},
        {"Jason (player_jason)", "杰森（player_jason）"},
        {"Protagonist", "主角"},
        {"Lucia (player_lucia)", "露西娅（player_lucia）"},
        {"Protagonist Archetype A", "主角原型 A"},
        {"Protagonist Archetype B", "主角原型 B"},
        {"Leonida Alligator", "莱昂尼达短吻鳄"},
        {"Wildlife", "野生动物"},
        {"Tiger Shark", "虎鲨"},
        {"Lock Hair", "锁定发型"},
        {"Keeps your current Hair when randomizing.", "随机搭配时保留当前发型。"},
        {"Hair", "发型"},
        {"Lock Hat", "锁定帽子"},
        {"Keeps your current Hat when randomizing.", "随机搭配时保留当前帽子。"},
        {"Hat", "帽子"},
        {"Lock Glasses", "锁定眼镜"},
        {"Keeps your current Glasses when randomizing.", "随机搭配时保留当前眼镜。"},
        {"Lock Top", "锁定上衣"},
        {"Keeps your current Top when randomizing.", "随机搭配时保留当前上衣。"},
        {"Top", "上衣"},
        {"Lock Jacket", "锁定外套"},
        {"Keeps your current Jacket when randomizing.", "随机搭配时保留当前外套。"},
        {"Jacket", "外套"},
        {"Lock Legs", "锁定下装"},
        {"Keeps your current Legs when randomizing.", "随机搭配时保留当前下装。"},
        {"Legs", "下装"},
        {"Lock Shoes", "锁定鞋子"},
        {"Keeps your current Shoes when randomizing.", "随机搭配时保留当前鞋子。"},
        {"outfits", "套装"},
        {"Removes worn full-body outfits/jumpsuits/dresses and clears story outfit overrides.", "卸下套装、连体衣或连衣裙。"},
        {"hats", "头饰"},
        {"Removes worn hats, caps, and helmets.", "卸下帽子或头盔。"},
        {"eyewear", "眼镜"},
        {"Removes worn glasses and eyewear.", "卸下眼镜。"},
        {"masks", "面具"},
        {"Removes worn masks and facewear.", "卸下面具或面罩。"},
        {"shirts_full", "上衣"},
        {"Removes worn t-shirts, shirts, sweatshirts, hoodies, and tops.", "卸下 T 恤、衬衫、卫衣等上衣。"},
        {"coats", "外套"},
        {"Removes worn jackets, coats, and vests.", "卸下夹克、大衣或马甲。"},
        {"pants", "下装"},
        {"Removes worn pants, shorts, skirts, and leggings.", "卸下长裤、短裤、半身裙或紧身裤。"},
        {"boots", "鞋袜"},
        {"Removes worn shoes and socks.", "卸下鞋和袜子。"},
        {"accessories", "配饰"},
        {"Removes worn bags, gloves, headphones, and body armor.", "卸下背包、手套、耳机和防弹衣。"},
        {"jewelry", "首饰"},
        {"Removes worn necklaces, watches, bracelets, and rings.", "卸下项链、手表、手链和戒指。"},
        {"Remove Full Outfit / Jumpsuit", "卸下套装或连体衣"},
        {"Remove Hat / Headwear", "卸下帽子或头饰"},
        {"Remove Glasses / Eyewear", "卸下眼镜"},
        {"Remove Mask / Facewear", "卸下面具或面罩"},
        {"Remove Shirt / Top", "卸下衬衫或上衣"},
        {"Remove Jacket / Coat", "卸下夹克或大衣"},
        {"Remove Pants / Bottoms", "卸下裤子或下装"},
        {"Remove Shoes / Footwear", "卸下鞋袜"},
        {"Remove Bag / Accessories", "卸下包袋或配饰"},
        {"Remove Jewelry / Watch", "卸下首饰"},
        {"VERIFIED PED & WILDLIFE", "已验证的角色与野生动物"},
        {"LIVE LOADED PED MODELS", "已加载的模型"},
        {"LIVE OUTFIT PRESETS", "已加载的穿搭预设"},
        {"LIVE CATALOG ITEMS & KITS", "已加载的物品和套件"},
        {"WARDROBE (JASON)", "衣柜（杰森）"},
        {"WARDROBE (LUCIA)", "衣柜（露西娅）"},
        {"Auto-filtered to Lucia (Female/Any) when OFF.", "关闭时只显示露西娅可用的女款和通用款。"},
        {"Live IS_MODEL_A_PED filter active. Toggle ON to show unshipped entries too.", "模型筛选已启用，开启此项也会显示未发布的模型。"},
        {"CLOTHING CATEGORIES (31) - JASON", "服装分类（31 类） · 杰森"},
        {"HAIR & BODY CATEGORIES (12) - JASON", "发型与身体装饰（12 类） · 杰森"},
        {"CLOTHING CATEGORIES (31) - LUCIA", "服装分类（31 类） · 露西娅"},
        {"HAIR & BODY CATEGORIES (12) - LUCIA", "发型与身体装饰（12 类） · 露西娅"},
        {"CLOTHING CATEGORIES (31) - ALL", "服装分类（31 类） · 全部"},
        {"HAIR & BODY CATEGORIES (12) - ALL", "发型与身体装饰（12 类） · 全部"},
        {"Default (Clear)", "默认（清除）"},
        {"Special Mood A", "特殊表情 A"},
        {"Special Mood B", "特殊表情 B"},
        {"Happy", "开心"},
        {"Angry", "愤怒"},
        {"Focused / Aiming", "专注／瞄准"},
        {"Injured", "受伤"},
        {"Stressed", "紧张"},
        {"Drunk", "醉酒"},
        // Inventory pages: kit records, descriptions and numbered effect names.
        { "Acquire or equip individual verified GTA VI weapons (respects inventory slots).", "逐件获取或装备武器，受背包槽位限制。" },
        { "1-click verified GTA VI 1.0.2.1 weapon loadouts (Street Starter, Tactical SWAT, Heavy Firepower, Stealth Ops) + Save/Apply Current Loadout.", "一键应用街头入门、特警战术、重型火力或潜行行动预设，也可保存和应用自己的套装。" },
        { "Refills ammunition across all carried verified weapons and restores your active weapon.", "为所有携带的武器补满弹药，并恢复原先装备的武器。" },
        { "Raises protagonist longarm slot cap [2..50] via INVENTORY::_SET_LONGARM_CARRY_LIMIT (default 2, hard-clamped at 50).", "调整主角可携带的长枪数量上限（2 至 50）。" },
        { "Longarm Carry Limit unavailable (no player inventory)", "未找到角色背包，无法调整长枪上限。" },
        { "Keeps reserve ammo infinite across all weapons via WEAPON::_SET_PED_INFINITE_AMMO_ALL.", "开启后，所有武器的备用弹药不再减少。" },
        { "Infinite Ammo ON", "无限弹药已开启" },
        { "Infinite Ammo OFF", "无限弹药已关闭" },
        { "Eliminates reloading via WEAPON::_SET_PED_INFINITE_AMMO_CLIP (clip + CombatAttribute 0x6B).", "开启后无需重新装填。" },
        { "No Reload / Infinite Clip ON", "免换弹已开启" },
        { "No Reload / Infinite Clip OFF", "免换弹已关闭" },
        { "Persistent explosive ammo cheat via PLAYER::_SET_EXPLOSIVE_AMMO_CHEAT (CPlayerInfo+0x10A bit 0).", "持续启用游戏内的爆炸弹药效果。" },
        { "Explosive Ammo ON", "爆炸弹药已开启" },
        { "Explosive Ammo OFF", "爆炸弹药已关闭" },
        { "Persistent fire ammo cheat via PLAYER::_SET_FORCE_PLAYER_CHEAT_FLAG (CPlayerInfo+0x10A bit 1).", "持续启用游戏内的燃烧弹药效果。" },
        { "Fire Ammo ON", "燃烧弹药已开启" },
        { "Fire Ammo OFF", "燃烧弹药已关闭" },
        { "Scales outgoing damage 100x across damage types 0..18 via PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE.", "将角色造成的伤害提高至 100 倍。" },
        { "One-Hit Kill ON (100x Outgoing)", "一击必杀已开启（100 倍）" },
        { "One-Hit Kill OFF", "一击必杀已关闭" },
        { "Scales outgoing damage across damage types 0..18 via PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE.", "调整角色造成的伤害倍数。" },
        { "Teleports you to where your weapon shots land.", "将角色传送至命中位置。" },
        { "Safely deletes any world entity you shoot (excludes player & current vehicle).", "移除命中的场景实体，受保护的目标除外。" },
        { "Delete Gun ON", "删除枪已开启" },
        { "Delete Gun OFF", "删除枪已关闭" },
        { "Launches a spawned vehicle forward along your aim whenever you shoot.", "沿瞄准方向发射游戏载具。" },
        { "Vehicle Cannon ON", "载具发射器已开启" },
        { "Vehicle Cannon OFF", "载具发射器已关闭" },
        { "Vehicle Cannon Ammo", "发射载具类型" },
        { "Selects which verified 1.0.2.1 vehicle model the Vehicle Cannon fires.", "选择载具发射器使用的车型。" },
        { "Coquette D10", "艳妇D10" },
        { "Launches any aimed vehicle, ped, or prop skyward when shot.", "使瞄准的载具、行人或物体腾空。" },
        { "Launch Gun ON", "弹射枪已开启" },
        { "Launch Gun OFF", "弹射枪已关闭" },
        { "Telekinetically pick up, float, drop gently, or throw the nearest NPC or vehicle (15-80 m/s).", "使用引力控制抓起、悬浮、放下或抛出目标。" },
        { "HOLDING VEH", "已抓取载具" },
        { "HOLDING NPC", "已抓取角色" },
        { "Detonates an explosion at your weapon impact point.", "在游戏中的命中位置触发爆炸特效。" },
        { "Drops a 5-blast cluster around your weapon impact point.", "在命中位置周围触发五次爆炸特效。" },
        { "Explosion Type", "爆炸效果类型" },
        { "Verified 1.0.2.1 eExplosionTag (0-67) for Explosion Gun, Airstrike Gun, and World blast.", "选择爆炸枪、空袭枪与世界菜单共用的特效编号（0 至 67）。" },
        { "Detonate Explosion Ahead", "触发前方爆炸特效" },
        { "Triggers the selected 1.0.2.1 eExplosionTag 12m ahead via 7-cell FIRE::ADD_EXPLOSION.", "在角色前方 12 米处播放选中的爆炸效果。" },
        { "Refills ammunition in your equipped weapon.", "补满当前装备的弹药。" },
        { "Current weapon ammo refilled", "当前弹药已补满" },
        { "Clears all carried weapon categories (Class 1, Shortarms, Longarms).", "移除角色携带的所有武器。" },
        { "All weapons removed", "已移除所有武器" },
        { "Captures up to 6 currently carried verified 1.0.2.1 weapons for 1-click re-equip.", "保存当前携带的最多 6 件武器，方便一键重新装备。" },
        { "Equips your previously captured custom weapon loadout with full ammo.", "应用之前保存的自定义套装并补满弹药。" },
        { "Empty", "空" },
        { "Clear Saved Loadout", "清除已保存的套装" },
        { "Clears the saved custom weapon loadout slot.", "清空自定义套装存档。" },
        { "Saved weapon loadout cleared", "已清除保存的武器套装" },
        { "Clear Existing Slots Before Loadout", "应用套装前清空现有槽位" },
        { "Removes existing carried weapons cleanly before applying a loadout preset so slots never drop weapons.", "应用预设前先移除现有装备，避免因槽位不足而掉落。" },
        { "Vice Starter Kit", "罪城入门套装" },
        { "Balanced street loadout: Klose K17, Vom Feuer VF5 SMG, Girardi AZ1200 shotgun, and Combat Knife.", "均衡搭配：克洛泽K17、冯·伏厄VF5、吉拉迪AZ1200、战斗刀。" },
        { "Tactical Assault Kit", "战术突击套装" },
        { "Precision combat kit: Duke 556, Hillinger M306 TMR, Klose K17 MCD, and Frag Grenades.", "战术组合：公爵556、希林格M306 TMR、克洛泽K17 MCD、破片手榴弹。" },
        { "Heavy Chaos Kit", "重型混乱套装" },
        { "Maximum firepower: AdB M350 Combat MG, Hauners H-AT RPG, Deever Tech GLR40, and Sticky Bombs.", "重型组合：AdB M350、豪纳斯H-AT、迪弗科技GLR40、黏弹。" },
        { "Stealth Kit", "潜行套装" },
        { "Covert recon kit: Schlamm DRX pistol, AdB PD-90 SMG, Fairview FF-SR sniper, and Flash Grenades.", "潜行组合：施拉姆DRX、AdB PD-90、美景FF-SR、闪光手榴弹。" },
        { "Street Starter", "街头入门" },
        { "Everyday Leonida loadout: Klose K17, Vom Feuer VF5, Girardi AZ1200, Combat Knife, and Molotovs.", "克洛泽K17、冯·伏厄VF5、吉拉迪AZ1200、战斗刀、燃烧瓶。" },
        { "Tactical SWAT", "特警战术" },
        { "Breach & clear loadout: Duke 556, Goodwin Comshot 12, Klose K17 MCD, Baton, and Flash Grenades.", "公爵556、古德温爆射管12、克洛泽K17 MCD、警棍、闪光手榴弹。" },
        { "Heavy Firepower", "重型火力" },
        { "All-out firepower: AdB M350 Combat MG, Hauners H-AT RPG, Wortham WCR1, Sledgehammer, and Sticky Bombs.", "AdB M350、豪纳斯H-AT、沃瑟姆WCR1、大锤、黏弹。" },
        { "Stealth Ops", "潜行行动" },
        { "Silent recon loadout: Fairview FF-SR, AdB PD-90, Schlamm DRX, Hunting Knife, and Flash Grenades.", "美景FF-SR、AdB PD-90、施拉姆DRX、猎刀、闪光手榴弹。" },
        { "No saved weapon loadout yet", "尚未保存武器套装" },
        { "No carried verified weapons found to save", "没有可保存的装备" },
        { "Acquired Coil Shocker. Equip requested.", "已获得线圈电击枪，正在请求装备。" },
        { "Saved Loadout", "已保存套装" },
        { "-1: Don't Care", "-1：自动" },
        { "0: Grenade", "0：手榴弹" },
        { "1: Sticky Bomb", "1：黏弹" },
        { "2: Molotov", "2：燃烧瓶" },
        { "3: Molotov (Volatile)", "3：强效燃烧瓶" },
        { "4: Hi-Octane", "4：高辛烷燃料" },
        { "5: Car", "5：汽车" },
        { "6: Plane", "6：飞机" },
        { "7: Petrol Pump", "7：加油机" },
        { "8: Steam Jet", "8：蒸汽喷射" },
        { "9: Flame Jet", "9：火焰喷射" },
        { "10: Water Hydrant", "10：消防栓" },
        { "11: Boat", "11：船只" },
        { "12: Bullet", "12：子弹" },
        { "13: Smoke Grenade", "13：烟雾弹" },
        { "14: BZ Gas", "14：毒气" },
        { "15: Gas Canister", "15：气罐" },
        { "16: Extinguisher", "16：灭火器" },
        { "17: Train", "17：列车" },
        { "18: Flame Jet (Explode)", "18：火焰喷射爆炸" },
        { "19: Vehicle Bullet", "19：车载弹药" },
        { "20: Bird Crap", "20：鸟粪" },
        { "21: Firework", "21：烟花" },
        { "22: Torpedo", "22：鱼雷" },
        { "23: Torpedo (Underwater)", "23：水下鱼雷" },
        { "24: Lantern", "24：灯笼" },
        { "25: Dynamite", "25：炸药" },
        { "26: Dynamite Stack", "26：成堆炸药" },
        { "27: Dynamite (Volatile)", "27：强效炸药" },
        { "28: Air Tank", "28：气瓶" },
        { "29: Placed Dynamite", "29：已放置的炸药" },
        { "30: Fire Arrow", "30：火箭矢" },
        { "31: Dynamite Arrow", "31：爆炸箭" },
        { "32: Phosphorous Bullet", "32：磷弹" },
        { "33: Lightning Strike", "33：闪电" },
        { "34: Tracking Arrow", "34：追踪箭" },
        { "35: Motorbike", "35：摩托车" },
        { "36: Gas Canister Jet", "36：气罐喷射" },
        { "37: Flare", "37：信号弹" },
        { "38: Rocket", "38：火箭" },
        { "39: Tanker", "39：油罐车" },
        { "40: Tank Shell", "40：坦克炮弹" },
        { "41: Gas Canister (Small)", "41：小型气罐" },
        { "42: Gas Canister (Medium)", "42：中型气罐" },
        { "43: Gas Canister (Large)", "43：大型气罐" },
        { "44: Petrol Can", "44：油桶" },
        { "45: Truck", "45：卡车" },
        { "46: Extinguisher (Foam)", "46：泡沫灭火器" },
        { "47: Extinguisher (Powder)", "47：干粉灭火器" },
        { "48: Extinguisher (Water)", "48：水基灭火器" },
        { "52: Air Jet", "52：气流喷射" },
        { "53: Flashbang", "53：闪光弹" },
        { "54: Proximity Mine", "54：感应地雷" },
        { "55: Gas Barrel", "55：燃气桶" },
        { "56: Helicopter", "56：直升机" },
        { "57: Car Engine", "57：汽车引擎" },
        { "58: Breaching Charge", "58：破拆特效" },
        { "61: Electric Car", "61：电动汽车" },
        { "63: Water Hydrant (Low)", "63：低压消防栓" },
        { "64: Uncracked Tag", "64：未知特效" },
        { "65: Uncracked Tag", "65：未知特效" },
        { "66: Uncracked Tag", "66：未知特效" },
        { "67: Uncracked Tag", "67：未知特效" },
        { "49: Uncracked Tag", "49：未知特效" },
        { "50: Uncracked Tag", "50：未知特效" },
        { "51: Uncracked Tag", "51：未知特效" },
        { "59: Uncracked Tag", "59：未知特效" },
        { "60: Uncracked Tag", "60：未知特效" },
        { "62: Uncracked Tag", "62：未知特效" },
        // Catalog names: local zh-CN labels, with configuration qualifiers.
        { "Progen Emerus", "艾梅鲁斯" },
        { "Piccia Furia", "狂热" },
        { "Grotti Itali RSX", "义塔力RSX" },
        { "Taci Ragno", "小蜘蛛" },
        { "Pegassi Tempesta", "风暴" },
        { "Truffade Thrax", "特拉克斯" },
        { "Pegassi Vitello", "小牛" },
        { "Granforma Zorrusso", "佐路索" },
        { "Declasse Akane", "阿卡尼" },
        { "Obey Animus", "安尼姆斯" },
        { "Bravado Banshee", "女妖" },
        { "Grotti Carbonizzare", "汗血宝马" },
        { "Dinka Chavos XS", "查沃斯XS" },
        { "Pfister Comet S2", "陆上彗星S2" },
        { "Invetero Coquette", "艳妇" },
        { "Invetero Coquette D10", "艳妇D10" },
        { "Ubermacht Cypher", "塞弗" },
        { "Obey 8F Drafter", "8F尾随者" },
        { "'90 Annis Elegy", "'90挽歌" },
        { "Fathom FR36", "FR36" },
        { "'85 Karin Futo", "'85福多" },
        { "'92 Willard Grouse", "'92松鸡" },
        { "Pfister Growler", "嚎叫者" },
        { "Ocelot Jugular", "扼喉" },
        { "Pfister Neon", "霓虹" },
        { "Ascot Paragon", "帕拉贡" },
        { "Maibatsu Penumbra", "半影使者" },
        { "'97 Maibatsu Penumbra FF", "'97半影使者FF" },
        { "Coil Raiden", "雷电" },
        { "Benefactor Schafter V12", "莎夫特V12" },
        { "Benefactor Schafter S", "莎夫特S" },
        { "Benefactor Spritz", "史普兹" },
        { "Dinka Sugoi", "斯国一" },
        { "Emperor Sultan", "王者" },
        { "Obey Tailgater S", "密探S" },
        { "Emperor Vectre", "韦柯特" },
        { "Albany V-STR", "V-STR" },
        { "Reynolds Kit Car", "组装车" },
        { "'85 Dinka Blista", "'85旅行家" },
        { "'95 Grotti Cheetah", "'95猎豹" },
        { "'88 Pfister Comet", "'88陆上彗星" },
        { "'64 Invetero Coquette", "'64艳妇" },
        { "'96 Pegassi Infernus", "'96炼狱魔" },
        { "'64 Declasse Mamba GT", "'64曼巴GT" },
        { "'85 Ubermacht Sentinel", "'85卫士" },
        { "'61 Sirius Sungrazer", "'61噬日" },
        { "'67 Transgressor", "'67不羁" },
        { "Bravado Bogan", "莽汉" },
        { "'65 Albany Buccaneer", "'65风流海盗" },
        { "'07 Bravado Buffalo", "'07猛牛" },
        { "'19 Bravado Buffalo", "'19猛牛" },
        { "'65 Dundreary Chino", "'65奇诺" },
        { "'59 Albany Devanity", "'59虚华" },
        { "'72 Schyster Deviant", "'72异类" },
        { "Vapid Dominator", "公路霸者" },
        { "Vapid Dominator ASP", "公路霸者ASP" },
        { "Vapid Dominator GT", "公路霸者GT" },
        { "'65 Vapid Dominator", "'65公路霸者" },
        { "Bravado Gauntlet Hellfire", "铁腕地狱火" },
        { "'69 Bravado Gauntlet Custom", "'69铁腕改装版" },
        { "'50 Albany Hermes", "'50赫耳墨斯" },
        { "'32 Vapid Hustler", "'32赫斯勒" },
        { "'95 Declasse Impaler SZ", "'95刺刑官SZ" },
        { "'80 Declasse Impaler", "'80刺刑官" },
        { "'77 Albany Manana", "'77明日之星" },
        { "'77 Imponte Phoenix", "'77不死鸟" },
        { "'72 Declasse Picador", "'72斗牛士" },
        { "'82 Imponte Ruiner", "'82灭世暴徒" },
        { "'56 Vapid Slamvan", "'56大满贯皮卡" },
        { "'68 Classique Stallion", "'68种马" },
        { "'55 Vapid Stanier", "'55史塔尼亚" },
        { "'72 Declasse Tulip", "'72郁金" },
        { "'78 Declasse Tulip M-100", "'78郁金M-100" },
        { "'74 Declasse Vamos", "'74瓦魔狮" },
        { "Declasse Vigero ZX Convertible", "活力够ZX敞篷版" },
        { "Schyster PMP 700", "PMP 700" },
        { "Vapid Shifter", "速达" },
        { "Buckingham Windsor Drop", "温莎敞篷版" },
        { "Ubermacht APOC", "APOC" },
        { "'93 Dundreary Arcturus", "'93大角星" },
        { "Karin Asterope GZ", "爱硕普GZ" },
        { "Clarion", "号角" },
        { "'85 Albany Emperor", "'85皇霸天" },
        { "'98 Karin Feroci", "'98超速" },
        { "Karin Intruder", "入侵者" },
        { "'90 Willard Lasso", "'90套索" },
        { "'20 Declasse Impaler", "'20刺刑官" },
        { "'83 Willard Moocher", "'83慕彻" },
        { "'71 Declasse Parkland", "'71乐园" },
        { "Albany Primo", "初代" },
        { "'98 Vapid Stanier", "'98史塔尼亚" },
        { "Vapid Stanier G2", "史塔尼亚G2" },
        { "'95 Willard Trotter", "'95迅走" },
        { "Transient", "威拉德" },
        { "'85 Schyster Woodland", "'85林地" },
        { "Bravado Aphid", "蚜虫" },
        { "BF Greta", "格蕾塔" },
        { "Maibatsu Iota", "毫厘" },
        { "Vapid Lowline", "矮牛" },
        { "Nagasaki Tao", "小淘" },
        { "Karin Vivanite", "维瓦尼特" },
        { "Vapid Aleutian", "阿留申" },
        { "Karin Allander", "致远" },
        { "Pfister Astron", "宇航" },
        { "Gallivanter Baller", "行者" },
        { "Gallivanter Baller ST-D", "行者ST-D" },
        { "Albany Cavalcade XL", "骑兵XL" },
        { "Bravado Dorado", "剑鱼" },
        { "Benefactor Dubsta", "迪布达" },
        { "Declasse Granger", "农夫" },
        { "Declasse Granger 3600LX", "农夫3600LX" },
        { "Bravado Gresley XT", "情欲猎手XT" },
        { "Buckingham Jubilee", "吉伯力" },
        { "Dundreary Landstalker XL", "追捕者XL" },
        { "Canis Mesa", "炎魔" },
        { "Vapid Montagne", "岚山" },
        { "Vapid Montagne XL", "岚山XL" },
        { "'92 Mammoth Patriot", "'92爱国者" },
        { "Ubermacht Rebla GTS", "瑞巴GTS" },
        { "Benefactor Schutzen", "速神" },
        { "Pegassi Toros", "奔牛" },
        { "Benefactor XLS", "XLS" },
        { "'77 BF Bandito", "'77匪徒" },
        { "'73 Injection", "'73沙丘征服者" },
        { "Mer-Can Blast", "爆轰" },
        { "Nagasaki Street Blazer", "街头烈焰" },
        { "'82 Canis Crawler", "'82攀登者" },
        { "'67 Dominator Buggy", "'67公路霸者巴吉版" },
        { "DZY 200", "DZY 200" },
        { "DZY 80", "DZY 80" },
        { "'95 Annis Hellion", "'95恶人" },
        { "Canis Kamacho", "卡马乔" },
        { "Vapid Marshall", "马绍尔" },
        { "Mer-Can Outlaw", "不法之徒" },
        { "'86 Declasse Rancher", "'86蓝彻" },
        { "'84 Karin Rebel", "'84叛逆男女" },
        { "Vapid Riata", "利雅塔" },
        { "'70 Vapid Riata", "'70利雅塔" },
        { "Bravado Swamp Blaster", "泽地爆冲" },
        { "Dinka Verus", "维鲁斯" },
        { "HVY Wastelander", "拓荒者" },
        { "Bravado Bison", "野牛" },
        { "Bravado Bison 1800", "野牛1800" },
        { "Bravado Bison 3800", "野牛3800" },
        { "'95 Bravado Bison", "'95野牛" },
        { "'95 Bravado Bison 900", "'95野牛900" },
        { "'84 Declasse Bobcat XL", "'84山猫XL" },
        { "Vapid Caracara 4x4", "卡拉卡拉四驱车" },
        { "Karin Contender", "争夺者" },
        { "'55 Declasse Bobcat 500", "'55山猫500" },
        { "'70 Vapid Ganado", "'70劲牛" },
        { "Vapid Guardian TX2", "守护者TX2" },
        { "Vapid Montagne Pickup", "岚山皮卡" },
        { "Vapid Reclaimer", "追索者" },
        { "'70 Vapid Reclaimer", "'70追索者" },
        { "Vapid Sandking XL", "大脚霸王XL" },
        { "Vapid Sandking XT", "大脚霸王XT" },
        { "'81 Declasse Walton", "'81瓦尔顿" },
        { "'67 Declasse Yosemite", "'67约塞米蒂" },
        { "Declasse Yosemite 1500", "约塞米蒂1500" },
        { "Brute Boxville", "厢村" },
        { "'98 Declasse Burrito", "'98小驴" },
        { "'78 Osprey Journey", "'78安旅者" },
        { "Bravado Sojourn", "旅居" },
        { "Vapid Rumpo", "澜波" },
        { "Vapid Speedo", "劲速" },
        { "Brute Taco Van", "玉米饼餐车" },
        { "'74 Bravado Youga", "'74游侠" },
        { "'79 Bravado Youga XL", "'79游侠XL" },
        { "Principe Alvino V1", "阿尔维诺V1" },
        { "LCC Avarus", "阿瓦鲁斯" },
        { "Blade 500", "500" },
        { "Nagasaki Carbon RS", "碳纤RS" },
        { "'72 Western Cliffhanger", "'72高潮" },
        { "Dinka Double-T", "双T" },
        { "'72 Dinka Enduro", "'72恩斗罗" },
        { "Principe Esskey", "爱时吉" },
        { "Ubermacht FCR 1000", "FCR 1000" },
        { "Principe Lectro", "雷克卓" },
        { "Maibatsu Manchez", "曼切兹" },
        { "Western Nightblade", "夜刃" },
        { "Nagasaki Nimbe", "光耀" },
        { "Pulsebike", "脉动摩托" },
        { "Maibatsu Sanchez", "桑切斯" },
        { "Nagasaki SFB 1000", "SFB 1000" },
        { "Western Sovereign 107", "君主107" },
        { "Western Zombie Bobber", "鞭尸者" },
        { "Tuff BMX", "BMX" },
        { "Walter Cruiser", "巡航者" },
        { "Walter Crusher", "破路" },
        { "Shift-E FAN-E", "E帆" },
        { "Del Perro Erode", "易骑得" },
        { "Walter Lombike", "隆班单车" },
        { "Boomazoom", "宝玛速" },
        { "Del Perro Scorcher", "先驱者" },
        { "Endurex Aerobike", "气动自行车" },
        { "Wheelchair", "轮椅" },
        { "Airgator Airboat 09", "风鳄" },
        { "Seashark Azure", "湛蓝" },
        { "Bombora S23 CCS", "潜浪" },
        { "Calder CB69", "惊涛" },
        { "Decker Crake", "苦恶鸟" },
        { "Rugger Cretacean", "白垩" },
        { "Calder Dibnah", "狄普娜" },
        { "Dingus Como", "小艇" },
        { "Hulls Flatdeck", "平板船" },
        { "Rugger Fortune", "好运" },
        { "Rugger Hemming", "85赫名" },
        { "Inflatable Flamingo", "充气火烈鸟" },
        { "Inflatable Towring", "充气坐圈" },
        { "Jetmax", "极速快艇" },
        { "Crest Kayak", "皮划艇" },
        { "L35P", "L35P" },
        { "Calder Marquis", "水上侯爵" },
        { "Dingus Nepa", "内帕" },
        { "Hulls Pontoon", "浮桥船" },
        { "Rugger Rhode", "罗德" },
        { "Hulls Seacab", "水上出租" },
        { "Sea Enchantress", "海上魔女" },
        { "Hydroblast", "小海鲨" },
        { "Seashark Sedna", "赛德娜" },
        { "Calder Shasa", "珍水" },
        { "Lure Predator L20S", "L20S" },
        { "Speeder 700 GT", "700 GT" },
        { "Shitzu Squalo", "思快乐快艇" },
        { "Calder Torlan", "托兰" },
        { "Voyager", "巡游" },
        { "Calder Yakuruna", "水中灵" },
        { "Annihilator", "歼灭者" },
        { "Bottcher Buzzard", "秃鹰直升机" },
        { "Hauners Cargobob", "运兵直升机" },
        { "Buckingham Maverick", "小蛮牛" },
        { "Nagasaki Sea Sparrow", "海雀" },
        { "SuperVolito", "超级沃利托" },
        { "Buckingham Swift", "斯威夫特" },
        { "Buckingham Volatus", "弗拉图斯" },
        { "Streamer 216-C", "流光216-C" },
        { "Airmule", "飞骡" },
        { "Mammoth Dodo", "嘟嘟鸟" },
        { "Bottcher Duster", "洒药机" },
        { "Lapwing 300-H", "300-H" },
        { "Bottcher 020", "020" },
        { "Bottcher 015A", "015A" },
        { "Lapwing Mallard", "野鸭" },
        { "Lapwing Mammatus", "天行巨兽" },
        { "Lapwing Nimbus", "灵气" },
        { "Buckingham Shamal", "夏玛尔" },
        { "Declasse Ambulance", "救护车" },
        { "Interstate Ambulance", "救护车" },
        { "Dingus Garda", "海卫" },
        { "MTL Pumper", "泵浦消防车" },
        { "Buckingham Police Maverick", "警用小蛮牛" },
        { "Brute Police Riot", "警用防暴车" },
        { "Hauners APC", "装甲运兵车" },
        { "Hauners Brigade", "劲旅" },
        { "Hauners P-996 LAZER", "P-996天煞" },
        { "Hauners Rhino Tank", "犀牛坦克" },
        { "Hauners Ridgway", "里奇威" },
        { "Buckingham Valkyrie", "女武神" },
        { "'97 Interstate Benson", "'97班森" },
        { "Cartright Biff", "倾卸车" },
        { "Cartright Hauler", "搬运者" },
        { "JoBuilt MB2-10", "MB2-10" },
        { "Maibatsu Mule", "猛骡" },
        { "MTL Packer", "车辆运送车" },
        { "'81 JoBuilt Phantom Custom", "'81魅影改装版" },
        { "'99 Interstate Stockade", "'99拦截者" },
        { "HVY Bulldozer", "推土车" },
        { "MTL CR5013", "起重机" },
        { "B3000 Excavator", "B3000挖掘机" },
        { "Dump", "矿石搬运车" },
        { "Lifta", "叉它" },
        { "JoBuilt Rubble", "砂通天" },
        { "TH42 Telehandler", "TH42伸缩臂叉车" },
        { "Declasse D7700", "D7700" },
        { "Whiffler Airport Bus", "机场巴士" },
        { "Whiffler Bus", "巴士" },
        { "Whiffler Dashound", "白狗巴士" },
        { "Brute Rental Bus", "租赁巴士" },
        { "Vapid Shuttle", "驳乐" },
        { "HVY Airtug", "行李拖车" },
        { "Maibatsu Caddy", "高尔夫球车" },
        { "'82 Maibatsu Caddy", "'82高尔夫球车" },
        { "Furrow TC 2350", "犁沟TC 2350" },
        { "'32 Vapid Golfer", "'32高小夫" },
        { "Mucker", "施肥人" },
        { "Brute Ripley", "机场牵引车" },
        { "Sprayer", "喷洒机" },
        { "Spreader", "撒播机" },
        { "'80 Interstate Yankee", "'80洋基" },
        { "'99 Jack Sheepe Fieldmaster", "'99农耕机" },
        { "Bale Trailer", "草捆拖车" },
        { "Freight Trailer", "货运拖车" },
        { "Grain Trailer", "谷物拖车" },
        { "Quad Trailer", "小型拖车" },
        { "Advert Trailer", "广告拖车" },
        { "Baggage Trailer", "行李拖车" },
        { "Boat Trailer", "船用拖车" },
        { "Trailer", "挂车" },
        { "Gooseneck Trailer", "鹅颈拖车" },
        { "Trailers", "拖车" },
        { "Wyman Trailer", "怀曼拖车" },
        { "Freight '86", "货运列车" },
        { "Freight Car", "货运车皮" },
        { "Freight Grain", "货运集装箱" },
        { "Metromule", "轻轨运骡" },
        { "Metrotrain", "轻轨列车" },
        { "Tanker", "TR5000" },
        { "AML 205", "AML 205" },
        { "AML C2", "AML C2" },
        { "Whiffler Bus (Damaged)", "巴士（损坏版）" },
        { "Whiffler Bus (Fragment)", "巴士（碎片版）" },
        { "Declasse Ambulance 1", "救护车 · 1" },
        { "Declasse Ambulance 2", "救护车 · 2" },
        { "Declasse Ambulance 3", "救护车 · 3" },
        { "Declasse Ambulance 4", "救护车 · 4" },
        { "Declasse Ambulance 5", "救护车 · 5" },
        { "Declasse Ambulance 6", "救护车 · 6" },
        { "Interstate Ambulance (Alternate)", "救护车（另一款）" },
        { "Police APC", "警用装甲运兵车" },
        { "Police Bison 1800 1", "警用野牛1800 · 1" },
        { "Police Bison 1800 2", "警用野牛1800 · 2" },
        { "Police Blast", "警用爆轰" },
        { "Police Brigade", "警用劲旅" },
        { "Police Buffalo (2007)", "警用'07猛牛（2007年款）" },
        { "Police Buffalo 1", "警用'19猛牛 · 1" },
        { "Police Buffalo 2", "警用'19猛牛 · 2" },
        { "Police Buffalo 3", "警用'19猛牛 · 3" },
        { "Police Buzzard 1", "警用秃鹰直升机 · 1" },
        { "Police Buzzard 2", "警用秃鹰直升机 · 2" },
        { "Police Buzzard 3", "警用秃鹰直升机 · 3" },
        { "Police Buzzard 4", "警用秃鹰直升机 · 4" },
        { "Police Buzzard 5", "警用秃鹰直升机 · 5" },
        { "Police Garda 1", "警用海卫 · 1" },
        { "Police Garda 2", "警用海卫 · 2" },
        { "Police Garda 3", "警用海卫 · 3" },
        { "Police Garda 4", "警用海卫 · 4" },
        { "Police Coquette", "警用艳妇D10" },
        { "Police Como", "警用小艇" },
        { "Police Gauntlet 1", "警用铁腕地狱火 · 1" },
        { "Police Gauntlet 2", "警用铁腕地狱火 · 2" },
        { "Police Granger", "警用农夫" },
        { "Coast Guard Granger 3600LX", "海岸警卫队农夫3600LX" },
        { "Police Landstalker", "警用追捕者XL" },
        { "Police Lowline 1", "警用矮牛 · 1" },
        { "Police Lowline 2", "警用矮牛 · 2" },
        { "Police Lowline 3", "警用矮牛 · 3" },
        { "Police Lowline 4", "警用矮牛 · 4" },
        { "Police Lowline 5", "警用矮牛 · 5" },
        { "Police Lowline 6", "警用矮牛 · 6" },
        { "Police Lurepredator", "警用L35P" },
        { "Police Montagne", "警用岚山" },
        { "Police Maverick 1", "警用小蛮牛 · 1" },
        { "Police Maverick 2", "警用小蛮牛 · 2" },
        { "Police Maverick 3", "警用小蛮牛 · 3" },
        { "Police Maverick 4", "警用小蛮牛 · 4" },
        { "Police Maverick 5", "警用小蛮牛 · 5" },
        { "Police Maverick 6", "警用小蛮牛 · 6" },
        { "Police Maverick 7", "警用小蛮牛 · 7" },
        { "Police Maverick 8", "警用小蛮牛 · 8" },
        { "Police Maverick 9", "警用小蛮牛 · 9" },
        { "Police Maverick 10", "警用小蛮牛 · 10" },
        { "Police Rhode", "警用罗德" },
        { "Police Riot 1", "警用防暴车 · 1" },
        { "Police Riot 2", "警用防暴车 · 2" },
        { "Police Riot 3", "警用防暴车 · 3" },
        { "Police Riot (Standard Kit) 1", "警用防暴车（标准套件） · 1" },
        { "Police Riot (Standard Kit) 2", "警用防暴车（标准套件） · 2" },
        { "Police Stanier G2 1", "警用史塔尼亚G2 · 1" },
        { "Police Stanier G2 2", "警用史塔尼亚G2 · 2" },
        { "Police Stanier G2 3", "警用史塔尼亚G2 · 3" },
        { "Police Stanier G2 4", "警用史塔尼亚G2 · 4" },
        { "Police Tempesta", "警用风暴" },
        { "Police Verus", "警用维鲁斯" },
        { "Military Patriot 1", "军用'92爱国者 · 1" },
        { "Military Patriot 2", "军用'92爱国者 · 2" },
        { "Military Patriot 3", "军用'92爱国者 · 3" },
        { "Military Patriot 4", "军用'92爱国者 · 4" },
        { "Whiffler Bus (Alternate)", "巴士（另一款）" },
        { "Sojourn Taxi", "旅居出租车" },
        { "MTL Packer (Alternate)", "车辆运送车（另一款）" },
        { "Stanier G2 Taxi 1", "史塔尼亚G2出租车 · 1" },
        { "Stanier G2 Taxi 2", "史塔尼亚G2出租车 · 2" },
        { "Stanier G2 Taxi 3", "史塔尼亚G2出租车 · 3" },
        { "Lifeguard Verus", "救生维鲁斯" },
        { "Duke 1922", "公爵1922" },
        { "Fairview Kalinga .50", "美景卡林加.50" },
        { "Girardi ES18", "吉拉迪ES18" },
        { "Girardi ES9", "吉拉迪ES9" },
        { "Klose K17", "克洛泽K17" },
        { "Klose K17 MCD", "克洛泽K17 MCD" },
        { "Schlamm DRX", "施拉姆DRX" },
        { "Scorpio Nipper .38", "天蝎座尼珀.38" },
        { "Duke Mustang .357", "公爵野马.357" },
        { "Hawk & Little .38", "霍克与立德.38" },
        { "Hawk & Little Morgan", "霍克与立德摩根" },
        { "Scorpio Akulus", "天蝎座阿库鲁斯" },
        { "Wortham WCR1", "沃瑟姆WCR1" },
        { "AdB PD-90", "AdB PD-90" },
        { "BZI Vatra", "BZI瓦特拉" },
        { "Deever Tech DSG", "迪弗科技DSG" },
        { "Schlamm DW-9", "施拉姆DW-9" },
        { "Vom Feuer VF5", "冯·伏厄VF5" },
        { "Vom Feuer VF5C", "冯·伏厄VF5C" },
        { "Wortham W-10", "沃瑟姆W-10" },
        { "Zhang Wu Type 9", "掌武9型" },
        { "Fortune & Son Gorse 425", "福穹金雀花425" },
        { "Fortune & Son Moreland 850", "福穹莫兰德850" },
        { "Girardi AZ1200", "吉拉迪AZ1200" },
        { "Girardi Super400", "吉拉迪超级400" },
        { "Girardi Verro", "吉拉迪维罗" },
        { "Goodwin Comshot 12", "古德温爆射管12" },
        { "Kozlov KVGA-12", "科兹洛夫KVGA-12" },
        { "Mason & Keen Longshot", "梅森与基恩远射" },
        { "Mason & Keen Shortstraw", "梅森与基恩短管" },
        { "Shrewsbury Drifter", "舒兹伯利漂泊者" },
        { "Shrewsbury Hobo", "舒兹伯利流浪汉" },
        { "AdB FRA", "AdB FRA" },
        { "Duke 556", "公爵556" },
        { "Hillinger Heathen", "希林格异教徒" },
        { "Kozlov Hind", "科兹洛夫雌鹿" },
        { "Kozlov KZ-59", "科兹洛夫KZ-59" },
        { "Vom Feuer VF-G1", "冯·伏厄VF-G1" },
        { "Hawk & Little Mediator", "霍克与立德调停者" },
        { "Hillinger M306", "希林格M306" },
        { "Hillinger M306 TMR", "希林格M306 TMR" },
        { "Wortham W-14", "沃瑟姆W-14" },
        { "Wortham W-22", "沃瑟姆W-22" },
        { "Fairview FF-50", "美景FF-50" },
        { "Fairview FF-SR", "美景FF-SR" },
        { "Fortune & Son Laird 350", "福穹莱尔德350" },
        { "Shrewsbury SM-69", "舒兹伯利SM-69" },
        { "Shrewsbury SMS-01", "舒兹伯利SMS-01" },
        { "AdB M350 Combat MG", "AdB M350" },
        { "Goodwin LMG 6", "古德温LMG 6" },
        { "Arras Bullhead", "阿拉斯蛮牛头" },
        { "Deever Tech GLR40", "迪弗科技GLR40" },
        { "Hauners H-AT RPG", "豪纳斯H-AT" },
        { "Hillinger Boomer", "希林格爆破者" },
        { "Arras Flasher", "阿拉斯闪光" },
        { "Flash Grenade", "闪光手榴弹" },
        { "Frag Grenade", "破片手榴弹" },
        { "Molotov", "汽油弹" },
        { "Sticky Bomb", "黏弹" },
        { "Aluminum Bat", "铝棒" },
        { "Baseball Bat", "棒球棒" },
        { "Baton", "警棍" },
        { "Brass Knuckles", "铜质指虎" },
        { "Bushcraft Knife", "野外生存刀" },
        { "Chef's Knife", "厨师刀" },
        { "Claw Hammer", "羊角锤" },
        { "Cleaver", "剁刀" },
        { "Club Hammer", "石工锤" },
        { "Combat Knife", "战斗小刀" },
        { "Crowbar", "撬棍" },
        { "Diving Knife", "潜水刀" },
        { "EDC Knife", "日常小刀" },
        { "Fillet Knife", "片鱼刀" },
        { "Hunting Knife", "猎刀" },
        { "Machete", "开山刀" },
        { "Mallet", "木槌" },
        { "Pipe", "管子" },
        { "Pipe Wrench", "管钳扳手" },
        { "Pool Cue", "台球杆" },
        { "Shovel", "铁锹" },
        { "Sledgehammer", "大锤" },
        { "Spade", "铲子" },
        { "Survival Knife", "生存刀" },
        { "Switchblade", "弹簧刀" },
        { "Torque Wrench", "扭矩扳手" },
        { "Vegetable Knife", "蔬菜刀" },
        { "Wrench", "扳手" },
        { "Binoculars", "双筒望远镜" },
        { "Camera", "相机" },
        { "Fishing Rod", "鱼竿" },
        { "Flashlight", "手电筒" },
        { "Gas Can", "油桶" },
        { "Metal Detector", "金属探测器" },
        { "Basketball", "篮球" },
        { "Driver", "高尔夫球杆" },
        { "Easter Egg", "复活节彩蛋" },
        { "Football", "橄榄球" },
        { "Iron", "高尔夫球杆" },
        { "Mini Football", "迷你橄榄球" },
        { "Mini Putter", "高尔夫球杆" },
        { "Putter", "高尔夫球杆" },
        { "Tennis Racket", "网球拍" },
        { "Volleyball", "排球" },
        { "Wedge", "高尔夫球杆" },
        { "Wheee Disc", "哇咿飞盘" },
        { "Coil Shocker", "线圈电击枪" },
        { "Super", "超级跑车" },
        { "SUPER", "超级跑车" },
        { "Verified supercars.", "已验证的超级跑车。" },
        { "Sports", "跑车" },
        { "SPORTS", "跑车" },
        { "Verified sports cars.", "已验证的跑车。" },
        { "Sports Classics", "经典跑车" },
        { "SPORTS CLASSICS", "经典跑车" },
        { "Verified classic sports cars.", "已验证的经典跑车。" },
        { "Muscle", "肌肉车" },
        { "MUSCLE", "肌肉车" },
        { "Verified muscle cars.", "已验证的肌肉车。" },
        { "Coupes", "双门轿跑" },
        { "COUPES", "双门轿跑" },
        { "Verified coupes.", "已验证的双门轿跑车。" },
        { "Sedans", "轿车" },
        { "SEDANS", "轿车" },
        { "Verified sedans.", "已验证的轿车。" },
        { "Compacts", "紧凑型车" },
        { "COMPACTS", "紧凑型车" },
        { "Verified compact cars.", "已验证的紧凑型车。" },
        { "SUVs", "运动型多用途车" },
        { "SUVS", "运动型多用途车" },
        { "Verified SUVs.", "已验证的SUV。" },
        { "Off-Road", "越野车" },
        { "OFF-ROAD", "越野车" },
        { "Verified off-road vehicles and 4x4s.", "已验证的越野车和四驱车。" },
        { "Pickups & Trucks", "皮卡与卡车" },
        { "PICKUPS & TRUCKS", "皮卡与卡车" },
        { "Verified pickup trucks and work rigs.", "已验证的皮卡和工程卡车。" },
        { "Vans", "厢式车" },
        { "VANS", "厢式车" },
        { "Verified vans and campers.", "已验证的厢式车和露营车。" },
        { "Motorcycles", "摩托车" },
        { "MOTORCYCLES", "摩托车" },
        { "Verified motorcycles and dirt bikes.", "已验证的摩托车和越野摩托车。" },
        { "Bicycles & Mobility", "自行车与代步车" },
        { "BICYCLES & MOBILITY", "自行车与代步车" },
        { "Verified bicycles, e-bikes, and mobility scooters.", "已验证的自行车、电动自行车和代步车。" },
        { "Boats & Watercraft", "船艇" },
        { "BOATS & WATERCRAFT", "船艇" },
        { "Verified boats, airboats, kayaks, and watercraft.", "已验证的船只、风扇艇及皮划艇。" },
        { "Helicopters", "直升机" },
        { "HELICOPTERS", "直升机" },
        { "Verified helicopters.", "已验证的直升机。" },
        { "Planes", "飞机" },
        { "PLANES", "飞机" },
        { "Verified airplanes and jets.", "已验证的固定翼飞机和喷气机。" },
        { "Military", "军用载具" },
        { "MILITARY", "军用载具" },
        { "Verified military armor and combat aircraft.", "已验证的军用装甲车辆和军机。" },
        { "Commercial", "商用载具" },
        { "COMMERCIAL", "商用载具" },
        { "Verified commercial haulers and cargo trucks.", "已验证的商用牵引车和货车。" },
        { "Industrial", "工业载具" },
        { "INDUSTRIAL", "工业载具" },
        { "Verified heavy industrial and construction equipment.", "已验证的重型工业和建筑设备。" },
        { "Utility", "工具车" },
        { "UTILITY", "工具车" },
        { "Verified farm, airport, and utility vehicles.", "已验证的农用车、机场车辆和多用途车辆。" },
        { "TRAILERS", "挂车" },
        { "Verified cargo, boat, and specialized trailers.", "已验证的货运挂车、船用拖车和特种挂车。" },
        { "Trains", "列车" },
        { "TRAINS", "列车" },
        { "Verified locomotives, metrotrains, and rail cars.", "已验证的机车、地铁和列车车厢。" },
        { "Damage Variants", "损坏版本" },
        { "DAMAGE VARIANTS", "损坏版本" },
        { "Verified damaged and fragment vehicle variants.", "已验证的损坏和碎片版本的载具。" },
        { "Pistols", "手枪" },
        { "Pistols (8)", "手枪 (8)" },
        { "8 verified pistols.", "浏览手枪目录，共 8 项。" },
        { "Revolvers", "左轮手枪" },
        { "Revolvers (5)", "左轮手枪 (5)" },
        { "5 verified revolvers.", "浏览左轮手枪目录，共 5 项。" },
        { "SMGs", "冲锋枪" },
        { "SMGs (8)", "冲锋枪 (8)" },
        { "8 verified submachine guns.", "浏览冲锋枪目录，共 8 项。" },
        { "Shotguns", "霰弹枪" },
        { "Shotguns (11)", "霰弹枪 (11)" },
        { "11 verified shotguns.", "浏览霰弹枪目录，共 11 项。" },
        { "Assault & Tactical Rifles", "突击与战术步枪" },
        { "Assault & Tactical Rifles (11)", "突击与战术步枪 (11)" },
        { "6 assault rifles + 5 tactical rifles.", "浏览突击与战术步枪目录，共 11 项。" },
        { "Snipers", "狙击步枪" },
        { "Snipers (5)", "狙击步枪 (5)" },
        { "5 verified sniper rifles.", "浏览狙击步枪目录，共 5 项。" },
        { "Heavy, LMGs & Launchers", "重型武器与发射器" },
        { "Heavy, LMGs & Launchers (8)", "重型武器与发射器 (8)" },
        { "LMGs, launchers, flare & stun guns.", "浏览重型武器与发射器目录，共 8 项。" },
        { "Explosives", "爆炸物" },
        { "Explosives (4)", "爆炸物 (4)" },
        { "Grenades, molotovs, sticky bombs.", "浏览爆炸物目录，共 4 项。" },
        { "Melee", "近战武器" },
        { "Melee (28)", "近战武器 (28)" },
        { "Knives, bats, hammers, machetes, tools.", "浏览近战武器目录，共 28 项。" },
        { "Tools & Sports", "工具与运动器材" },
        { "Tools & Sports (18)", "工具与运动器材 (18)" },
        { "Camera, binoculars, fishing rod, sports.", "浏览工具与运动器材目录，共 18 项。" },
        { "Spawn by Name / 0xHash", "按模型名或哈希生成" },
        { "Enter any vehicle model name (MM3-64) or 64-bit 0xHash, then press Enter to spawn it with the current Spawn Options.", "输入载具模型名或以 0x 开头的 64 位哈希，按回车应用当前设置生成载具。" },
        { "Enter a vehicle model name or 0x... hash64", "请输入模型名或以 0x 开头的 64 位哈希" },
        { "Save and spawn custom vehicle setups (god mode, tyres, nitrous, top speed, lights).", "保存和调用自定义载具预设，包括无敌、轮胎、氮气、极速和灯光。" },
        { "View all starred vehicles, star current vehicle, or clear favorites (favorites.json).", "查看收藏的载具、收藏当前载具或清空收藏夹。" },
        { "Star vehicles with Left/Right, F7, or Gamepad X to pin them here (favorites.json).", "使用左右键、F7 或手柄 X 键收藏载具。" },
        { "Quick Search & Filter", "快速搜索与筛选" },
        { "VEHICLE SPAWNER", "载具刷车器" },
        { "VEHICLE", "载具" },
        { "ACQUIRE / EQUIP", "获取 / 装备武器" },
        { "Requests the Coil Shocker (taser). The game may reject giving or equipping it for this character.", "请求获取线圈电击枪。当前角色可能无法获取或装备此物品。" },
        { "Vehicle Type", "载具类型" },
        { "Reset All Filters", "重置全部筛选" },
        { "Clears Letter, Brand, and Type filters back to All.", "将首字母、品牌和类型筛选恢复为全部。" },
        { "Filter by vehicle domain (Favorites, Street, Off-Road, Air, Water, Utility, Military).", "按收藏、公路、越野、空中、水上、工具或军用分类筛选。" },
        { "Star / Unstar Current Vehicle", "收藏或取消收藏当前载具" },
        { "Clear All Favorites", "清空收藏夹" },
        { "Cleared all favorite vehicles", "已清空收藏夹" },
        { "Custom Vehicle Presets", "自定义载具预设" },
        { "Favorite Vehicles", "收藏载具" },
        { "Manage Favorites", "管理收藏" },
        { "STARRED VEHICLES", "已收藏载具" },
        // -----------------------------------------------------------------
        // Menu UI Chrome, Status Banners, Search, Footer & HUD
        // -----------------------------------------------------------------
        {"MAIN", "主菜单"},
        {"MAIN MENU", "主菜单"},
        {"ON", "开"},
        {"OFF", "关"},
        {"On", "开"},
        {"Off", "关"},
        {"None", "无"},
        {"BACK", "返回"},
        {"BACK (B)", "返回 (B)"},
        {"BACK (Circle)", "返回 (Circle)"},
        {"Search catalog...", "搜索目录..."},
        {"FILTER: ", "筛选: "},
        {"INPUT", "输入"},
        {"ESC: CLEAR", "ESC: 清除"},
        {"ENTER / ESC", "回车确认 / ESC 取消"},
        {"/ or Ctrl+F", "/ 或 Ctrl+F"},
        {"TYPE...", "输入..."},
        {"No items available", "暂无可用项目"},
        {"No matching items", "无匹配项"},
        {"Waiting for game script thread (actions inactive)", "正在等待游戏脚本线程（操作暂未生效）"},
        {"Game script thread paused (actions pending)", "游戏脚本线程已暂停（操作排队中）"},
        {"Type name or 0xHash | Enter: Confirm | Backspace: Del | Esc: Cancel", "输入名称或 0xHash | 回车确认 | 退格删除 | Esc 取消"},
        {"Type to filter | Up/Down | PgUp/PgDn: Fast | Enter: Select | Esc: Clear", "输入筛选 | 上下选择 | PgUp/PgDn 翻页 | 回车确认 | Esc 清除"},
        {"Type to filter | Up/Down/PgUp/PgDn: Nav | Enter: Select | Esc: Clear", "输入筛选 | 上下/翻页导航 | 回车确认 | Esc 清除"},
        {"Arrows/D-Pad: Nav | PgUp/PgDn: Fast | Enter/A | Back/B | F4/", "方向键/十字键导航 | PgUp/PgDn 翻页 | 回车/A | 返回/B | F4/"},
        {"Arrows/D-Pad: Nav | Enter/A: Select | Back/B | F4/", "方向键/十字键导航 | 回车/A 选择 | 返回/B | F4/"},
        {"D-Pad/Stick: Nav | L1/R1: Page | Cross: Select | Circle: Back | F4/", "十字键/摇杆导航 | L1/R1 翻页 | Cross 选择 | Circle 返回 | F4/"},
        {"Cross: Select | Circle: Back | L1/R1: Step | F4/", "Cross 选择 | Circle 返回 | L1/R1 翻页 | F4/"},
        {"Active Controller", "当前手柄"},
        {"Arrows: Nav | PgUp/PgDn: Fast | Enter: Select | Back | F4: Hide", "方向键导航 | PgUp/PgDn 翻页 | 回车选择 | 退格返回 | F4 隐藏"},
        {"Arrows/PgUp/PgDn: Nav | Enter: Select | Backspace: Back | F4: Hide", "方向键/翻页导航 | 回车选择 | 退格返回 | F4 隐藏"},
        {"SPEED", "车速"},
        {"AREA", "区域"},
        {"HDG", "航向"},
        {"TIME", "时间"},
        {"NOCLIP", "穿墙"},
        {"FREECAM", "自由视角"},

        // -----------------------------------------------------------------
        // Main Menu Categories & Descriptions
        // -----------------------------------------------------------------
        {"Self Menu", "玩家选项"},
        {"Invincibility, movement, invisibility, noclip, and wallet cash.", "无敌、移速、隐身、穿墙飞行及现金管理。"},
        {"Wardrobe & Model Changer", "衣柜与模型切换"},
        {"Become ANY NPC/ped, copy outfits, equip live wardrobe presets/items, and adjust grooming.", "变身为任意 NPC/行人、复制穿搭、更换衣柜预设并调整外观细节。"},
        {"Wanted Level", "通缉等级"},
        {"Adjust or freeze wanted stars and crime response.", "调整或锁定通缉星级与警方响应。"},
        {"Vehicle Menu", "载具菜单"},
        {"Spawn vehicles, unlock, warp, repair, boost, nitrous, doors.", "刷车、解锁、传送入车、维修、加速、氮气、调校与姿态。"},
        {"Object Spawner", "物体生成器"},
        {"Human-scale world props, inspector (move/rotate/freeze/attach), and custom 0xHash spawning.", "生成世界道具、物体检查器（移动/旋转/冻结/附着）及自定义 0xHash。"},
        {"Weapon Menu", "武器菜单"},
        {"Acquire/equip individual weapons, infinite ammo, fun guns.", "获取与装备武器、无限弹药、伤害倍率与趣味武器。"},
        {"Teleport Menu", "传送菜单"},
        {"Waypoint warp (F6), verified landmarks, hops, saved spots.", "标点传送、莱昂尼达地标、方向瞬移与自定义坐标书签。"},
        {"Camera & Freecam", "相机与自由视角"},
        {"6-DoF freecam, live FOV, motion blur, and camera warp.", "六自由度自由视角、实时 FOV、动态模糊与第一人称视角。"},
        {"World & Time", "世界与时间"},
        {"Loaded weather presets, water, visual FX, traffic, clock.", "天气预设、水体波浪、画面滤镜、交通密度与游戏时钟。"},
        {"Luau Scripts", "Luau 脚本"},
        {"Live-enable, disable, hot-reload, and install .luau mods without alt-tabbing.", "无需切出游戏即可启用、禁用、热重载与安装 .luau 脚本模组。"},
        {"Extensions & Custom Menus", "扩展与自定义菜单"},
        {"Custom submenus, actions, and toggles registered by third-party C++ .asi plugins and .luau scripts.", "第三方 C++ .asi 插件与 .luau 脚本注册的自定义菜单与功能。"},
        {"Misc & Radio", "杂项与电台"},
        {"Radio skip, HUD/minimap visibility, and pause controls.", "电台切歌、HUD/小地图显示控制、实时诊断与暂停。"},
        {"Loadout Presets", "配置预设"},
        {"Save, apply, and delete JSON-backed vehicle/player loadouts.", "保存、应用与删除本地 JSON 载具/玩家配置方案。"},
        {"Settings", "菜单设置"},
        {"Menu theme, layout position, toggle key, and persistence.", "菜单语言、主题配色、布局缩放、快捷键与配置持久化。"},

        // -----------------------------------------------------------------
        // Submenu Subtitles
        // -----------------------------------------------------------------
        {"SELF MENU", "玩家选项"},
        {"WARDROBE & MODEL CHANGER", "衣柜与模型切换"},
        {"WANTED LEVEL", "通缉等级"},
        {"VEHICLE MENU", "载具菜单"},
        {"HANDLING & STANCE", "操控调校与姿态"},
        {"OBJECT SPAWNER", "物体生成器"},
        {"OBJECT INSPECTOR", "物体检查器"},
        {"WEAPON MENU", "武器菜单"},
        {"WEAPON LOADOUT PRESETS", "武器套装预设"},
        {"TELEPORT MENU", "传送菜单"},
        {"CAMERA & FREECAM", "相机与自由视角"},
        {"FREECAM / PHOTO MODE", "自由视角 / 拍照模式"},
        {"WORLD & TIME", "世界与时间"},
        {"WEATHER", "天气控制"},
        {"TIME OF DAY", "时间控制"},
        {"OCEAN & WATER", "海洋与水体"},
        {"VISUAL FX / POSTFX", "视觉特效 / 后期滤镜"},
        {"TRAFFIC & POPULATION", "交通与人口密度"},
        {"ZONES & PATHFIND", "区域与道路导航"},
        {"MISC & RADIO", "杂项与电台"},
        {"AUDIO & RADIO", "音频与电台"},
        {"LIVE DIAGNOSTICS", "实时诊断信息"},
        {"SETTINGS", "菜单设置"},
        {"SPAWN OPTIONS", "刷车选项"},
        {"MOD PARTS & COSMETICS (1.0.2.1)", "改装件与外观 (1.0.2.1)"},
        {"SIRENS, LIGHTS & APPEARANCE", "警笛、灯光与外观"},
        {"FAVORITE VEHICLES", "收藏载具"},
        {"VEHICLE PRESETS", "载具预设"},
        {"VEHICLE SEARCH & FILTER", "载具搜索与筛选"},
        {"PROTAGONIST (JASON <-> LUCIA)", "主角切换 (Jason <-> Lucia)"},
        {"CARRY / TELEKINESIS", "隔空抓取 / 念力投掷"},
        {"NEARBY NPC INSPECTOR", "附近 NPC 检查器"},
        {"OUTFIT PRESETS & LIVE ITEMS", "服装预设与实时物品"},
        {"STRIP / REMOVE BY SLOT TAG", "按槽位移除服装"},
        {"EXTENSIONS & CUSTOM MENUS", "扩展与自定义菜单"},
        {"WORLD POIS & SHOPS", "世界地标与商店"},
        {"ACQUIRE / EQUIP (106)", "获取 / 装备武器 (106)"},
        {"PISTOLS", "手枪"},
        {"REVOLVERS", "左轮手枪"},
        {"SMGS", "冲锋枪"},
        {"SHOTGUNS", "霰弹枪"},
        {"ASSAULT & TACTICAL", "突击与战术步枪"},
        {"SNIPERS", "狙击步枪"},
        {"HEAVY & LAUNCHERS", "重型武器与发射器"},
        {"EXPLOSIVES", "投掷物与爆炸物"},
        {"MELEE", "近战武器"},
        {"TOOLS & SPORTS", "工具与运动器材"},
        {"PED CATEGORY", "行人分类"},
        {"BODYGUARD CATEGORY", "保镖分类"},
        {"WARDROBE CATEGORY", "衣柜分类"},

        // -----------------------------------------------------------------
        // Section Headers
        // -----------------------------------------------------------------
        {"APPEARANCE", "外观与语言"},
        {"CONTROLS & QUICK HOTKEYS (OPT-IN)", "控制与快捷热键（可选）"},
        {"HUD, GAMEPAD & FEEDBACK", "HUD、手柄与反馈"},
        {"PERSISTENCE", "配置保存"},
        {"QUICK ACTIONS", "快捷操作"},
        {"SPAWNER & GARAGE", "刷车与车库"},
        {"PROTECTION & HANDLING", "防护与操控"},
        {"BOOST & NITROUS", "加速与氮气"},
        {"DOORS, LIGHTS & CONTROLS", "车门、灯光与控制"},
        {"HANDLING & DRIFT", "操控与漂移调校"},
        {"STANCE & WHEELS (1.0.2.1)", "底盘姿态与轮距倾角 (1.0.2.1)"},
        {"HANDLING PRESETS", "调校预设方案"},
        {"RESET & DIAGNOSTICS", "恢复原厂与状态"},
        {"RECOVERY & CURRENCY (WALLET / BANK / STASH)", "状态恢复与资金（钱包/银行/藏匿）"},
        {"COMBAT CHEATS & DAMAGE", "战斗增强与伤害"},
        {"FUN GUNS & SPECIAL AMMO", "趣味武器与特殊弹药"},
        {"WEAPONS & INVENTORY", "武器与背包"},
        {"1-CLICK WEAPON LOADOUTS", "一键武器套装"},
        {"WEAPON KITS", "武器组合包"},
        {"CUSTOM WEAPON LOADOUT", "自定义武器配置"},
        {"SELECT ONE WEAPON AT A TIME", "单件武器选择"},
        {"ACTIONS", "操作"},
        {"OPTIONS", "选项"},
        {"PROPERTIES", "属性"},
        {"TUNING", "参数微调"},
        {"CATEGORIES", "分类"},
        {"CUSTOM", "自定义"},
        {"MANAGE", "管理"},
        {"REMOVE", "移除"},
        {"LIVE STATUS", "实时状态"},
        {"PLAYER & REGION", "玩家与区域"},
        {"CURRENT VEHICLE", "当前载具"},
        {"WORLD & RUNTIME", "世界与运行时"},
        {"WORLD CONTROLS", "世界控制"},
        {"WEATHER CONTROLS", "天气控制"},
        {"STANDARD WEATHER PRESETS", "标准天气预设"},
        {"ATMOSPHERE PRESETS", "氛围组合预设"},
        {"CLOCK CONTROLS", "时钟控制"},
        {"OCEAN PRESETS", "海况预设"},
        {"FLOOD LEONIDA & WAVE SCALER", "水位与海浪倍率"},
        {"DENSITY MULTIPLIERS", "密度倍率"},
        {"AMBIENT SPAWNERS", "环境生成开关"},
        {"AREA CLEANUP", "区域清理"},
        {"BULK CLEANUP", "批量清理"},
        {"CAMERA ACTIONS", "相机操作"},
        {"FREECAM & PHOTO MODE", "自由视角与拍照模式"},
        {"FIRST-PERSON VIEW", "第一人称视角"},
        {"PHOTO MODE ENVIRONMENT", "拍照环境调整"},
        {"POSITION & TELEPORT", "坐标与传送"},
        {"MANAGE BOOKMARKS", "书签管理"},
        {"MANAGE SAVED SPOTS", "已存地点管理"},
        {"MANAGE SPAWNED", "已生成物体管理"},
        {"RADIO CONTROLS", "电台控制"},
        {"RADIO STATUS (1.0.2.1)", "电台状态 (1.0.2.1)"},
        {"EMERGENCY SIRENS", "紧急警笛"},
        {"LIGHTING CONTROLS", "灯光控制"},
        {"VERIFIED LIGHT-GROUP OVERRIDES", "车灯分组覆盖"},
        {"DIRT, ENGINE, NITROUS & DOORS", "污渍、引擎、氮气与车门"},
        {"LICENSE PLATE (8-CHAR MAX)", "自定义车牌（最多 8 字符）"},
        {"WINDOW TINT, ROOF, WHEELS & MUD", "车窗贴膜、敞篷、车轮与泥浆"},
        {"INSTALL VERIFIED MOD PARTS", "安装已验证改装件"},
        {"REMOVE VERIFIED MOD PARTS", "卸载已验证改装件"},
        {"SLOT INSPECTION", "槽位检查"},
        {"SPAWN OPTIONS", "刷车选项"},
        {"CUSTOMIZATION SUBMENUS", "自定义外观"},
        {"GROOMING & APPEARANCE", "角色清洁与表情"},
        {"OUTFITS & SNAPSHOTS", "服装与快照"},
        {"BECOME LIVE NPCS", "变身附近 NPC"},
        {"PROTAGONIST RECOVERY", "主角恢复"},
        {"POST-SWAP RECOVERY", "切换后恢复"},
        {"SQUAD MANAGEMENT", "小队管理"},
        {"RECRUIT & SPAWN (1.0.2.1 VERIFIED)", "招募与生成保镖"},
        {"ANIMPOSTFX STACKS (1.0.2.1)", "画面后期特效栈 (1.0.2.1)"},
        {"VISION MODES", "视觉模式"},
        {"TIMECYCLE MODIFIER", "滤镜修改器"},
        {"TIMECYCLE PRESETS", "滤镜预设"},
        {"TELEKINESIS / GRAVITY HOLD", "念力抓取 / 重力牵引"},
        {"SAVED LOADOUTS", "已保存配置"},
        {"CAPTURE & MANAGE", "保存与管理"},
        {"REGISTERED SUBMENUS", "已注册子菜单"},
        {"SCRIPT BRIDGE", "脚本桥接"},
        {"SCRIPTS FOLDER", "脚本目录"},
        {"SCRIPTS FOLDER ERROR", "脚本目录错误"},
        {"HOT-RELOAD ACTIVE", "热重载已启用"},
        {"NO EXTENSIONS REGISTERED", "暂无已注册扩展"},
        {"NO RECENT SPAWNS YET", "暂无最近刷车记录"},
        {"DANGER ZONE", "危险操作"},
        {"FEATURED PRESETS", "精选预设"},
        {"ROAD & PATHFIND UTILITIES", "道路传送"},
        {"LIVE LOCATION & ROAD TELEMETRY", "实时位置与道路信息"},
        {"MAP ZONE & QUICK POPULATION", "地图区域与人车密度"},
        {"SEARCH ALL LOCATIONS", "搜索所有地点"},
        {"NPC CATEGORIES", "NPC 分类"},
        {"NPC INSPECTOR", "NPC 检查器"},
        {"ANIMALS & WILDLIFE", "动物与野生生物"},
        {"POLICE, SWAT & FIRST RESPONDERS", "警察、特警与救援人员"},
        {"PICK ANY NPC", "选择任意 NPC"},
        {"WORLD PROPS (HUMAN-SCALE)", "常见尺寸世界道具"},
        {"CUSTOM PROP", "自定义道具"},
        {"NUDGE (+/-0.5M)", "微调位置 (+/-0.5米)"},
        {"ROTATE (+/-15 DEG)", "旋转角度 (+/-15度)"},
        {"SELECT BOOKMARK TO DELETE", "选择要删除的书签"},
        {"MODES & QUICK PRESETS", "模式与快捷预设"},
        {"QUICK ITEMS", "快捷项目"},
        {"LIVE & CUSTOM", "实时与自定义"},
        {"INVENTORY SLOTS", "背包槽位"},
        {"LOCAL SKY & CARDINAL EXPLORE", "本地天空与方向探索"},

        // -----------------------------------------------------------------
        // Settings Page (Appearance, Language, Controls, HUD, Persistence)
        // -----------------------------------------------------------------
        {"Language", "界面语言"},
        {"Switches menu UI language immediately. Drop custom .json files into plugins/locales/ to add more languages.", "立即切换菜单界面语言。将自定义 .json 文件放入 plugins/locales/ 即可扩展更多语言。"},
        {"Reload Locale Files", "重新加载语言文件"},
        {"Rescans plugins/locales/*.json for community translation packs and overrides.", "重新扫描 plugins/locales/*.json 中的社区语言包与覆盖翻译。"},
        {"Theme", "主题配色"},
        {"Switches header banner and accent color palette.", "切换菜单顶栏与强调色配色方案。"},
        {"Classic Blue", "经典蓝"},
        {"Vice Dusk", "罪城暮光"},
        {"Crimson", "绯红"},
        {"Emerald", "翡翠绿"},
        {"Midnight", "暗夜金"},
        {"UI Scale", "界面缩放"},
        {"Scales menu dimensions, typography, speedometer, and telemetry HUD for 1440p/4K or Steam Deck.", "缩放菜单尺寸、字号、车速表和遥测栏，适配 2K/4K 或掌机屏幕。"},
        {"Font Size", "字体大小"},
        {"Scales menu text on top of UI Scale, without changing the menu's size.", "在界面缩放基础上单独调节文字大小，不改变菜单面板尺寸。"},
        {"Menu Opacity", "菜单透明度"},
        {"Picture Previews", "图片预览"},
        {"Show a picture beside supported menu entries using the game's own artwork.", "在支持的菜单项旁显示游戏自带的预览图片。"},
        {"Adjusts menu and HUD panel background opacity (80% to 100%) without dimming text readability.", "调节菜单与 HUD 面板背景不透明度（80%–100%），不影响文字清晰度。"},
        {"Menu Width", "菜单宽度"},
        {"Normalized menu width (0.18 to 0.30 of screen width).", "菜单占屏幕宽度的比例（0.18–0.30）。"},
        {"Position X", "水平位置 X"},
        {"Horizontal menu anchor (0.01 to 0.75).", "菜单水平停靠位置（0.01–0.75）。"},
        {"Position Y", "垂直位置 Y"},
        {"Vertical menu anchor (0.01 to 0.40).", "菜单垂直停靠位置（0.01–0.40）。"},
        {"Toggle Key", "呼出快捷键"},
        {"Primary hotkey to open or hide the menu.", "打开或隐藏菜单的主快捷键。"},
        {"Noclip Quick Hotkey", "穿墙快捷热键"},
        {"Freecam Quick Hotkey", "自由视角快捷热键"},
        {"Waypoint TP Quick Hotkey", "标点传送快捷热键"},
        {"Heal & Repair Quick Hotkey", "回血修车快捷热键"},
        {"First-Person Quick Hotkey", "第一人称快捷热键"},
        {"Live Telemetry HUD", "实时遥测信息栏"},
        {"Shows a compact corner HUD bar with XYZ coords, clock, wanted stars, noclip status, and FPS.", "在屏幕角落显示紧凑信息栏（坐标、时间、通缉星级、穿墙状态与帧率）。"},
        {"Speedometer HUD", "数字车速表"},
        {"Enables the digital vehicle speedometer and selects KM/H or MPH units (persisted).", "启用载具数字车速表并选择 KM/H 或 MPH 单位（自动保存）。"},
        {"Xbox Gamepad Navigation", "Xbox 手柄导航"},
        {"Gamepad Open Combo", "手柄呼出组合键"},
        {"Menu Sound & Haptics", "菜单音效与震动"},
        {"Persist Core Gameplay Toggles", "记住核心开关状态"},
        {"Save Settings Now", "立即保存设置"},
        {"Load Saved Settings", "重新读取已存设置"},
        {"Reset Settings to Defaults", "恢复默认设置"},

        // -----------------------------------------------------------------
        // Vehicle Menu & NEW Handling & Stance Submenu
        // -----------------------------------------------------------------
        {"Handling & Stance", "操控调校与姿态"},
        {"Drift mode, engine power/torque, top speed boost, brake strength/bias, slammed suspension, camber, and track width (1.0.2.1).", "漂移低抓地模式、马力扭矩倍率、极速增强、刹车力度/偏置、绞牙降车身、外倾角与轮距调整（1.0.2.1）。"},
        {"Reset Handling & Stance to Stock", "一键恢复原厂调校与姿态"},
        {"Cleanly restores factory grip, power, top speed, brakes, and captured stock wheel height/camber/track baselines.", "完整恢复原厂抓地力、动力、极速、刹车以及当前载具的原始车高、倾角与轮距基准值。"},
        {"Drift Mode (Low Grip)", "漂移模式（低抓地力）"},
        {"Enables verified 1.0.2.1 SET_VEHICLE_REDUCE_GRIP low-grip physics for smooth tail-out drifting.", "启用 1.0.2.1 原生低抓地物理（SET_VEHICLE_REDUCE_GRIP），轻松起漂拉烟。"},
        {"Power / Torque Multiplier", "马力 / 扭矩倍率"},
        {"Scales engine drive torque via SET_VEHICLE_CHEAT_POWER_INCREASE (0.50x to 5.00x; 1.00x = Stock).", "通过 SET_VEHICLE_CHEAT_POWER_INCREASE 调节引擎扭矩倍率（0.50x–5.00x，1.00x 为原厂）。"},
        {"Top Speed Boost (%)", "极速增强 (%)"},
        {"Adjusts vehicle top speed via MODIFY_VEHICLE_TOP_SPEED (-50% to +100%; 0% = Stock).", "通过 MODIFY_VEHICLE_TOP_SPEED 调整最高车速上限（-50% 至 +100%，0% 为原厂）。"},
        {"Brake Strength", "刹车力度倍率"},
        {"Multiplies braking force while braking (0.50x to 3.00x; 1.00x = Stock).", "刹车时增强或减弱制动力度（0.50x–3.00x，1.00x 为原厂）。"},
        {"Brake Bias (Rear <-> Front)", "刹车偏置（后轮 <-> 前轮）"},
        {"Shifts braking feel between rear-biased drift entry (-1.0) and crisp front-biased stopping (+1.0).", "调节前后刹车分配：负值偏后轮便于入弯起漂，正值偏前轮增强直线制动。"},
        {"Suspension Height (All Wheels)", "整体悬挂高度（四轮联动）"},
        {"Raises or slams both front and rear axles together (-120 mm slammed to +120 mm lifted).", "同步升降前后悬架高度（-120mm 贴地低趴 至 +120mm 升高）。"},
        {"Front Suspension Height", "前轴悬挂高度"},
        {"Adjusts front axle ride height in millimetres (-120 mm slammed to +120 mm lifted).", "单独调节前轮悬架高度（毫米，负值降低车身，正值升高）。"},
        {"Rear Suspension Height", "后轴悬挂高度"},
        {"Adjusts rear axle ride height in millimetres (-120 mm slammed to +120 mm lifted).", "单独调节后轮悬架高度（毫米，负值降低车身，正值升高）。"},
        {"Front Wheel Camber", "前轮外倾角 (Camber)"},
        {"Tilts front wheel tops inward (negative degrees) or outward (positive) on the per-instance 1.0.2.1 wheel rig.", "调节前轮外倾角度（负值为经典外八/内倾姿态，仅影响当前车辆实例）。"},
        {"Rear Wheel Camber", "后轮外倾角 (Camber)"},
        {"Tilts rear wheel tops inward (negative degrees) or outward (positive) on the per-instance 1.0.2.1 wheel rig.", "调节后轮外倾角度（负值为经典外八/内倾姿态，仅影响当前车辆实例）。"},
        {"Front Track Width", "前轴轮距宽度"},
        {"Widens or narrows front axle track spacing in millimetres (-120 mm to +200 mm).", "调节前轮左右轮距增减量（毫米，正值更宽更齐边）。"},
        {"Rear Track Width", "后轴轮距宽度"},
        {"Widens or narrows rear axle track spacing in millimetres (-120 mm to +200 mm).", "调节后轮左右轮距增减量（毫米，正值更宽更齐边）。"},
        {"Preset: Stock", "预设：原厂出厂 (Stock)"},
        {"Preset: Street Drift", "预设：街头漂移 (Street Drift)"},
        {"Preset: Slammed Stance", "预设：低趴姿态 (Slammed Stance)"},
        {"Preset: Track Grip", "预设：赛道抓地 (Track Grip)"},
        {"Preset: Drag Rocket", "预设：直线加速 (Drag Rocket)"},
        {"Preset: Lifted Off-Road", "预设：越野升高 (Lifted Off-Road)"},
        {"Stance Backend Status", "姿态引擎状态"},
        {"Estimated Top Speed", "预估最高车速"},

        // -----------------------------------------------------------------
        // Common Vehicle Menu Actions & Toggles
        // -----------------------------------------------------------------
        {"Full Pit Stop (Repair + Wash + Refuel + Fix Wheels)", "一键整备（修车+洗车+加油+修胎）"},
        {"Flip Vehicle Upright", "翻转扶正载具"},
        {"Flip Upright Now", "立即扶正载具"},
        {"Clone Current Vehicle", "克隆当前载具"},
        {"Super Boost (Launch)", "超级弹射起步"},
        {"Seat Swap (Driver / Passenger)", "切换驾驶 / 副驾座位"},
        {"Quick-Spawn Top Favorite", "一键刷出置顶收藏车"},
        {"Pin / Unpin Current Vehicle to Favorites", "收藏 / 取消收藏当前载具"},
        {"Vehicle Spawner", "载具刷车器"},
        {"Police & Emergency", "警用与应急载具"},
        {"POLICE & EMERGENCY", "警用与应急载具"},
        {"Police, emergency and coast guard vehicles.", "警用、应急及海岸警卫队载具。"},
        {"Service & Buses", "服务载具与巴士"},
        {"SERVICE & BUSES", "服务载具与巴士"},
        {"Buses, shuttles, taxis and other service vehicles.", "巴士、接驳车、出租车及其他服务载具。"},
        {"VEHICLE CLASSES", "载具分类"},
        {"Spawn Options", "刷车选项"},
        {"Mod Parts (1.0.2.1)", "改装件 (1.0.2.1)"},
        {"Sirens, Lights & Appearance", "警笛、灯光与外观"},
        {"Warp Into Nearest Vehicle", "瞬移至最近空闲载具"},
        {"Unlock & Clear Hotwire", "解锁车门并清除搭线"},
        {"Vehicle God Mode", "载具无敌"},
        {"Auto-Repair Vehicle", "自动修复载具"},
        {"Bulletproof Tyres", "防弹轮胎"},
        {"Seatbelt (No Fly Thru Windscreen)", "安全带（防撞飞/防摔车）"},
        {"Prevent Auto-Shuffle to Driver", "禁止自动换至驾驶位"},
        {"Auto-Clean", "自动保持洁净"},
        {"Auto-Flip Upright", "翻车自动扶正"},
        {"Vehicle No Gravity", "载具无重力"},
        {"Repair & Wash Now", "立即维修并清洗"},
        {"Speed Boost Now", "立即向前加速"},
        {"Instant Stop Vehicle", "载具立即刹停"},
        {"Boost Speed Cap", "加速速度上限"},
        {"Horn Boost (Hold E)", "按喇叭加速（按住 E）"},
        {"Rainbow Paint Cycle", "彩虹车漆循环"},
        {"Vehicle Invisibility", "载具隐身"},
        {"Refill Nitrous & Fuel", "加满氮气与燃油"},
        {"Infinite Nitrous", "无限氮气"},
        {"Infinite Fuel", "无限燃油"},
        {"Top Speed Multiplier", "最高车速倍率"},
        {"Engine On / Off", "引擎开关"},
        {"Lock Doors", "锁定车门"},
        {"Open All Doors", "打开全部车门"},
        {"Close All Doors", "关闭全部车门"},
        {"Headlights", "前照灯"},
        {"Headlights Mode", "前照灯模式"},
        {"Hazard Lights", "双闪警示灯"},
        {"Interior Light", "车内阅读灯"},
        {"Interior Dome Light", "车内顶灯"},
        {"Handbrake", "手刹"},
        {"Burnout Mode", "原地烧胎模式"},
        {"Delete Current Vehicle", "删除当前载具"},
        {"Auto-Warp Into Spawned Vehicle", "刷车后自动进入驾驶位"},
        {"Delete Previous Spawned Vehicle", "刷车时删除上一辆载具"},
        {"Spawn Upgraded / Pit-Stopped", "刷车时自动满状态整备"},
        {"Spawn Godmode", "刷出的载具默认无敌"},
        {"Tag Spawned Vehicles on Minimap", "在小地图标记刷出的载具"},
        {"Emergency Siren", "紧急警笛开关"},
        {"Mute Siren Audio (Lights Only)", "警笛静音（仅闪烁警灯）"},
        {"High Beams / Fullbeam", "远光灯"},
        {"Left Turn Signal", "左转向灯"},
        {"Right Turn Signal", "右转向灯"},
        {"Exterior Dirt Level", "车身外部污渍"},
        {"Interior Dirt Level", "车内污渍"},
        {"Mud Level", "泥浆附着度"},
        {"Deep Wash (Exterior + Interior)", "深度精洗（车外+车内）"},
        {"Engine Health", "引擎耐久度"},
        {"Unbreakable Lights", "车灯防碎"},
        {"Wheels Can Break Off", "允许车轮脱落"},
        {"Reset Wheel Physics", "重置车轮物理状态"},
        {"Lower Convertible Roof", "放下敞篷车顶"},
        {"Raise Convertible Roof", "升起敞篷车顶"},
        {"Apply Dark Window Tint", "应用深色车窗膜"},
        {"Clear Window Tint", "清除车窗贴膜"},
        {"License Plate", "车牌文字"},
        {"Reset License Plate", "重置车牌"},

        // -----------------------------------------------------------------
        // Self, Wanted, Weapon, Teleport, Camera, World, Misc Controls
        // -----------------------------------------------------------------
        {"Full Player Reset (Heal + Armor + Clear Wanted + Clean)", "玩家一键满状态（满血+满甲+消星+清洁）"},
        {"Heal & Full Armor", "满血满护甲"},
        {"Refill Armor (6-Zone)", "补满六区护甲"},
        {"God Mode", "玩家无敌"},
        {"Infinite Health", "无限生命"},
        {"Bulletproof", "防弹"},
        {"Fireproof", "防火"},
        {"Explosionproof", "防爆"},
        {"Meleeproof", "防近战"},
        {"No Critical Hits", "免疫暴击"},
        {"No Ragdoll", "禁止布娃娃倒地"},
        {"Invisible", "角色隐身"},
        {"No Gravity", "无重力"},
        {"Super Jump", "超级跳跃"},
        {"Fast Run Speed", "奔跑速度倍率"},
        {"Infinite Stamina", "无限体力"},
        {"Infinite Focus", "无限专注力"},
        {"Never Drown", "永不溺水"},
        {"Infinite Breath", "无限水下呼吸"},
        {"Noclip", "穿墙飞行"},
        {"Noclip Speed", "穿墙速度"},
        {"Clean Ped / Clear Blood & Wetness", "清洁角色（清除血迹与水渍）"},
        {"Unstick / Rescue Self", "卡死脱困 / 回到安全地面"},
        {"Protagonist (Jason <-> Lucia)", "主角切换 (Jason <-> Lucia)"},
        {"Switch to Jason", "切换为 Jason"},
        {"Switch to Lucia", "切换为 Lucia"},
        {"Swap to Partner", "切换至搭档"},
        {"Restore Original Protagonist", "恢复原始主角"},
        {"Bodyguards & Companions", "保镖与同伴"},
        {"Carry / Gravity Hold", "隔空抓取 / 重力牵引"},
        {"Scenarios & Emotes", "动作与场景表情"},
        {"Animation Player", "动作与动画播放器"},
        {"ANIMATION PLAYER", "动作与动画播放器"},
        {"Protagonist Core Stats", "主角核心属性"},
        {"PROTAGONIST CORE STATS", "主角核心属性"},
        {"Mission Replay / Stage Launcher", "任务重玩 / 阶段启动器"},
        {"MISSION REPLAY / STAGE LAUNCHER", "任务重玩 / 阶段启动器"},
        {"Cash Bucket", "资金账户"},
        {"Check Cash Balance", "查询当前余额"},
        {"Check All Cash Balances", "查询全部账户余额"},
        {"Never Wanted", "永不通缉"},
        {"Clear Wanted Level Now", "立即清除通缉"},
        {"Set Wanted Level", "设置通缉星级"},
        {"Max Wanted Level", "最大通缉星级"},
        {"Crimes Add No Stars", "犯罪不加星"},
        {"Police Ignore Player", "警察无视玩家"},
        {"Everyone Ignore Player", "所有人无视玩家"},
        {"Acquire / Equip Weapon", "获取 / 装备武器"},
        {"Weapon Loadout Presets", "武器套装预设"},
        {"Refill Current Ammo", "补满当前武器弹药"},
        {"Refill All Ammo", "补满全部武器弹药"},
        {"Infinite Ammo", "无限弹药"},
        {"No Reload / Infinite Clip", "无需换弹 / 无限弹匣"},
        {"Explosive Ammo", "爆炸子弹"},
        {"Fire Ammo", "燃烧子弹"},
        {"One-Hit Kill", "一击必杀"},
        {"Damage Multiplier", "伤害倍率"},
        {"Longarm Carry Limit", "长枪携带上限"},
        {"Remove All Weapons", "移除所有武器"},
        {"Teleport Gun", "传送枪"},
        {"Explosion Gun", "爆炸枪"},
        {"Airstrike Gun", "空袭枪"},
        {"Delete Gun", "删除枪"},
        {"Vehicle Cannon", "载具发射器"},
        {"Launch / Gravity Gun", "击飞 / 重力枪"},
        {"Teleport to Waypoint", "传送到地图标点"},
        {"Undo Last Teleport", "撤销上次传送"},
        {"Teleport Forward (m)", "向前瞬移距离（米）"},
        {"Go Forward Now", "立即向前瞬移"},
        {"Teleport Up (m)", "向上瞬移距离（米）"},
        {"Go Up Now", "立即向上瞬移"},
        {"Teleport to Nearest Road", "传送到最近的道路"},
        {"Teleport to Safe Sidewalk", "传送到安全的人行道"},
        {"Teleport to Space (4000m)", "传送到高空 (4000米)"},
        {"Saved Bookmarks", "自定义书签"},
        {"Saved Locations", "已存地点"},
        {"Save Current Spot to Bookmarks", "保存当前位置为书签"},
        {"Save Current Position", "保存当前位置"},
        {"Save Current Spot", "保存当前地点"},
        {"Show Bookmark Blips on Minimap", "在小地图显示书签标记"},
        {"Freecam", "自由视角开关"},
        {"Free-Cam / Photo Mode", "自由视角 / 拍照模式"},
        {"Freecam / Photo Mode", "自由视角 / 拍照模式"},
        {"Freecam Speed", "自由视角移动速度"},
        {"Speed Preset", "飞行速度预设"},
        {"Slow", "慢速"},
        {"Normal", "标准"},
        {"Fast", "快速"},
        {"Turbo", "极速"},
        {"Camera Roll", "相机滚转倾斜"},
        {"Reset Roll", "重置滚转角度"},
        {"Freecam FOV", "自由视角视场角 (FOV)"},
        {"Freeze Player in Freecam", "自由视角时冻结角色"},
        {"Freeze World / Pause Clock", "冻结世界 / 暂停时钟"},
        {"Teleport Player to Camera", "将角色传送到相机位置"},
        {"Teleport Player to Freecam", "将角色传送到相机位置"},
        {"Diagnostics", "诊断与性能"},
        {"DIAGNOSTICS", "诊断与性能"},
        {"Plugin Performance", "插件性能分析器"},
        {"PLUGIN PERFORMANCE", "插件性能分析器"},
        {"Reset Peak Stats", "重置峰值统计"},
        {"Compact Perf HUD (FPS + Tick ms)", "精简性能 HUD (FPS + 耗时)"},
        {"Peak performance stats reset", "已重置峰值性能统计"},
        {"Perf HUD ON", "性能 HUD 已开启"},
        {"Perf HUD OFF", "性能 HUD 已关闭"},
        {"RUNTIME SUMMARY", "运行摘要"},
        {"PER-SUBSYSTEM TIMING", "各子系统耗时"},
        {"LUAU & EXTENSIONS BRIDGE", "Luau 与扩展桥接"},
        {"HUD & ACTIONS", "HUD 与操作"},
        {"First-Person Mode", "第一人称模式"},
        {"First-Person View", "第一人称视角"},
        {"First-Person FOV", "第一人称视场角 (FOV)"},
        {"First-Person in Vehicles", "载具内启用第一人称"},
        {"Reset Gameplay Camera", "重置游戏相机"},
        {"Weather", "天气"},
        {"Time", "时间"},
        {"Ocean & Water", "海洋与水体"},
        {"Visual FX / PostFX", "视觉特效 / 后期滤镜"},
        {"Traffic & Population", "交通与人口密度"},
        {"Zones & Pathfind", "区域与道路导航"},
        {"Freeze Time", "冻结游戏时间"},
        {"Freeze World Time", "冻结世界时间"},
        {"Clock Speed", "时间流逝倍率"},
        {"Time Scale / Slow-Mo", "时间缩放 / 慢动作"},
        {"Slow-Motion Preset", "慢动作预设"},
        {"Blackout / Disable Far Lights", "全城停电 / 关闭远景灯光"},
        {"Traffic Density Multiplier", "车流密度倍率"},
        {"Ped Crowd Density Multiplier", "行人密度倍率"},
        {"Parked Vehicle Density", "停放车辆密度"},
        {"Scenario Ped Density", "场景行人密度"},
        {"Ghost Town Mode (0x Traffic & Peds)", "空城模式（零车流与行人）"},
        {"Clear Area Around Player (100m)", "清理玩家周围区域 (100米)"},
        {"Clear Ambient Traffic Now", "立即清理环境交通"},
        {"Clear All Ambient Peds Now", "立即清理环境行人"},
        {"Audio & Radio", "音频与电台"},
        {"Live Diagnostics", "实时诊断"},
        {"Next Radio Track", "下一首电台曲目"},
        {"Next Unlocked Vehicle Station", "切换下一载具电台"},
        {"Turn Vehicle Radio Off", "关闭载具电台"},
        {"Hide Game HUD", "隐藏游戏 HUD"},
        {"Hide HUD", "隐藏 HUD"},
        {"Hide Minimap", "隐藏小地图"},
        {"Hide Radar / Minimap", "隐藏雷达 / 小地图"},
        {"Pause Game", "暂停游戏"},
        {"Night Vision", "夜视仪"},
        {"Thermal Vision", "热成像"},
        {"Stop All PostFX", "停止全部画面特效"},
        {"Reset All Visual FX", "重置全部视觉特效"},
        {"Save Current Loadout", "保存当前配置"},
        {"Apply Saved Loadout", "应用已存配置"},
        {"Delete Loadout...", "删除配置..."},
        {"Reload All Active Scripts", "重载全部已启用脚本"},
        {"Refresh List", "刷新列表"},
        {"Create Starter Script", "创建示例脚本"},
        {"Import / Install Example Mod", "导入 / 安装示例模组"},

        // -----------------------------------------------------------------
        // Right Badges & Common Toasts
        // -----------------------------------------------------------------
        {"COMBO", "组合"},
        {"CLONE", "克隆"},
        {"LAUNCH", "弹射"},
        {"SWAP", "切换"},
        {"PIN", "收藏"},
        {"STOCK", "原厂"},
        {"DRIFT", "漂移"},
        {"STANCE", "姿态"},
        {"TRACK", "赛道"},
        {"DRAG", "直线"},
        {"LIFT", "越野"},
        {"RESET", "重置"},
        {"TUNING", "调校"},
        {"Not in a vehicle", "当前未在载具中"},
        {"Handling & stance reset to stock", "载具操控与姿态已恢复原厂"},
        {"Drift Mode ON", "漂移模式已开启"},
        {"Drift Mode OFF", "漂移模式已关闭"},
        {"Locale files reloaded", "已重新加载语言文件"},
        {"Telemetry HUD ON", "实时遥测栏已开启"},
        {"Telemetry HUD OFF", "实时遥测栏已关闭"},
        {"Vehicle repaired & washed", "载具已修复并清洗"},
        {"Vehicle flipped upright", "载具已扶正"},
        {"Vehicle stopped", "载具已刹停"},
        {"Speed boost!", "加速启动！"},
        {"Super Boost launched!", "超级弹射已触发！"},
        {"Engine ON", "引擎已启动"},
        {"Engine OFF", "引擎已熄火"},
        {"Doors locked", "车门已锁定"},
        {"Doors unlocked", "车门已解锁"},
        {"Opened all doors", "已打开全部车门"},
        {"Closed all doors", "已关闭全部车门"},
        {"Nitrous & fuel refilled (100%)", "氮气与燃油已加满 (100%)"},
        {"Vehicle unlocked & hotwire cleared", "载具已解锁并清除搭线"},
        {"Warped into nearest vehicle", "已瞬移至最近载具"},
        {"Local player not ready", "本地玩家尚未就绪"},
        {"Settings saved", "设置已保存"},
        {"Settings loaded", "已加载设置"},
        {"Settings reset to defaults", "设置已恢复默认"},
        {"Ready (1.0.2.1)", "就绪 (1.0.2.1)"},
        {"Offline / Non-1.0.2.1", "离线 / 非 1.0.2.1"},
        {"Applied", "已应用"},
        {"Synced", "已同步"},
        {"Unsupported Build", "当前版本不支持"},
        {"4-Wheel Vehicles Only", "仅支持四轮载具"},
        {"Native Lowered Mode Active", "原生降底盘模式启用中"},
        {"Wheel State Changed", "车轮状态已变更"},
        {"Write Failed", "写入失败"},
    };
    return kTable;
}

bool starts_with(std::string_view s, std::string_view prefix) noexcept {
    return s.size() >= prefix.size() && s.substr(0u, prefix.size()) == prefix;
}

bool ends_with(std::string_view s, std::string_view suffix) noexcept {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

// Handles dynamic counter / parameterized UI strings in zh-CN cleanly without
// needing thousands of hard-coded number combinations.
// Match composed text at the display boundary. Keep IDs, coordinates, paths and
// input values intact; never translate a bare model name or script argument.
std::string zh_menu_fields(std::string_view key) {
    using V = std::string_view;
    const auto tr = [](V part) {
        const auto& table = builtin_zh_cn_table();
        const auto it = table.find(part);
        return std::string(it == table.end() ? part : it->second);
    };
    const auto between = [key](V pre, V post) -> V {
        if (key.size() <= pre.size() + post.size() || !key.starts_with(pre) || !key.ends_with(post)) return {};
        return key.substr(pre.size(), key.size() - pre.size() - post.size());
    };
    const auto num = [](V n) { return !n.empty() && n.find_first_not_of("0123456789.-") == V::npos; };
    const auto replace = [](std::string& text, V from, V to) {
        if (auto i = text.find(from); i != V::npos) text.replace(i, from.size(), to);
    };
    for (V road : {"On Road", "Off Road"}) {
        if (!key.starts_with(road) || !key.substr(road.size()).starts_with(" | ")) continue;
        const auto speed = key.substr(road.size() + 3);
        if (speed == "N/A") return tr(road) + " · 无数据";
        if (speed.ends_with(" MPH") && num(speed.substr(0, speed.size()-4)))
            return tr(road) + " · " + std::string(speed.substr(0,speed.size()-4)) + " 英里/小时";
    }
    if (key.ends_with(" MPH") && key.find(" KM/H | ") != V::npos) {
        std::string v(key);
        replace(v, " KM/H | ", " 公里/小时 · ");
        replace(v, " MPH", " 英里/小时");
        return v;
    }
    if (key.ends_with(" rad") && key.find(" deg / ") != V::npos) {
        std::string v(key);
        replace(v, " deg / ", " 度 / ");
        replace(v, " rad", " 弧度");
        return v;
    }
    if (key.starts_with("JASON (0x")) return "杰森 "+std::string(key.substr(6));
    if (key.starts_with("LUCIA (0x")) return "露西娅 "+std::string(key.substr(6));
    if (key.starts_with("Unknown (0x")) return "未知 " + std::string(key.substr(8));
    if (key.starts_with("Now: ")) return "当前：" + tr(key.substr(5));
    if (key.starts_with("Law pursuers: ")) return "追捕人数：" + std::string(key.substr(14));
    if (key.ends_with(" / 6 Stars")) return std::string(key.substr(0,key.size()-6)) + " 星";
    if (auto x=between("Rescans ", " for active, disabled, and example .luau mods."); !x.empty())
        return "重新扫描已启用、停用和示例脚本：" + std::string(x);
    if (auto x=between("Expected folder: ", ". Create it and choose Refresh List."); !x.empty())
        return "请创建文件夹并刷新列表：" + std::string(x);
    if (auto x=between("", " found"); num(x)) return "找到 " + std::string(x) + " 项";
    if (auto x=between("", " active"); num(x)) return std::string(x) + " 个运行中";
    if (auto x=between("", " via safe ground-sweep teleport."); !x.empty()) {
        if (const auto i=x.find(" — ("); i!=V::npos) return tr(x.substr(0,i)) + std::string(x.substr(i)) + "，探测地面后传送。";
    }
    if (auto x=between("Verified 1.0.2.1 surface anchor ", " with collision & ground probe."); !x.empty())
        return "已验证的地面定位点 " + std::string(x) + "，加载碰撞数据并探测地面。";
    if (auto x=between("Plays '", " in place via TASK_START_SCENARIO_IN_PLACE_HASH."); !x.empty())
        return "原地播放场景动作：" + std::string(x.substr(0,x.find('\''))) + "。";
    if (auto x=between("Enter: Play | Right/F7/X: Toggle Favorite | Key: ", ""); !x.empty())
        return "回车播放，右方向键、F7 或 X 切换收藏。动作标识：" + std::string(x);
    if (auto x=between("Enter to spawn '","]."); !x.empty()) {
        if (const auto i=x.find("' as bodyguard ["); i!=V::npos)
            return "回车生成保镖：" + std::string(x.substr(0,i)) + " [" + std::string(x.substr(i+16)) + "]。";
    }
    if (auto x=between("Spawn '"," as bodyguard."); !x.empty()) return "生成保镖：" + std::string(x.substr(0,x.find('\''))) + "。";
    constexpr V spawn = " | Enter to spawn as bodyguard [";
    if (auto i=key.find(spawn); i!=V::npos)
        return tr(key.substr(0,i)) + " · 回车生成保镖 [" + std::string(key.substr(i+spawn.size()));
    if (key.starts_with("Script: ") || key.starts_with("Bare script: ")) {
        std::string v(key);
        replace(v, "Bare script: ", "脚本：");
        replace(v, "Script: ", "脚本：");
        replace(v, " | Stage 1 hash: ", " · 阶段 1 哈希值：");
        replace(v, " | Stage 1: ", " · 阶段 1：");
        replace(v, " | Tier: ", " · 状态：");
        replace(v, " | Start Warp Available", " · 可传送至起点");
        replace(v, "none (stage 0 only)", "无（仅阶段 0）");
        replace(v, "：none", "：无");
        for (V status : {"UNTESTED","VERIFIED","CRASH RISK","NO THREAD","LAUNCHER"}) replace(v,status,tr(status));
        return v;
    }
    if (key.starts_with("Stage 1 (0x")) return "阶段 1 " + std::string(key.substr(8));
    if (key.starts_with("Custom (0x")) return "自定义 " + std::string(key.substr(7));
    if (auto x=between("Teleports near "," so open-world intro scenes & launchers stream in cleanly."); !x.empty()) {
        constexpr V split = " start trigger ";
        if (auto i=x.find(split);i!=V::npos)
            return "传送至《" + tr(x.substr(0,i)) + "》起点附近 " + std::string(x.substr(i+split.size())) + "，加载开场场景。";
    }
    if (key.starts_with("WAIT ") && key.ends_with("s") && num(between("WAIT ", "s")))
        return "等待 " + std::string(between("WAIT ", "s")) + " 秒";
    if (auto x=between("LOADED ("," arg)");num(x)) return "已加载（" + std::string(x) + " 个参数）";
    if (auto x=between("Loaded "," weather types");num(x)) return "已加载 " + std::string(x) + " 种天气";
    if (auto x=between("Found "," .luau script(s)");num(x)) return "找到 " + std::string(x) + " 个脚本";
    if (auto x=between("Found "," nearby NPC(s)");num(x)) return "附近有 " + std::string(x) + " 个 NPC";
    if (auto x=between("Found "," human-scale world prop(s)");num(x)) return "找到 " + std::string(x) + " 个常规物体";
    if (auto x=between("Discovered "," loaded ped model(s)");num(x)) return "找到 " + std::string(x) + " 个已加载的角色模型";
    if (auto x=between("Enter: Play | Right/F7/X: Unfavorite | Key: ",""); !x.empty())
        return "回车播放，右方向键、F7 或 X 取消收藏。动作标识：" + std::string(x);
    if (auto x=between("Permanently removes '","' from vise-menu-settings.json.");!x.empty())
        return "永久删除书签“" + std::string(x) + "”。";
    if (auto x=between("Permanently deletes loadout '","' from loadouts.json.");!x.empty())
        return "永久删除配置“" + std::string(x) + "”。";
    if (auto x=between("Apply loadout '"," (Right/F7/X: Delete)");!x.empty()) {
        std::string v(x);
        replace(v, "'", "”");
        replace(v, " | Vehicle: ", " · 载具：");
        replace(v, " | Plate: ", " · 车牌：");
        replace(v, " | Paint: ", " · 车漆：");
        replace(v, " | Teleports to saved spot", " · 传送到保存地点");
        return "应用配置“"+v+"（右方向键、F7 或 X 删除）";
    }
    if (key.ends_with(" | Enter/A: Safe Warp | X/F7: Delete spot.") ||
        key.ends_with(" | Enter/A: Async Warp | X/F7/Right: Delete bookmark.")) {
        auto loc=key.substr(0,key.rfind(" | Enter/A:"));
        auto i=loc.find(" (");
        if (i!=V::npos) {
            std::string info(loc.substr(i));
            replace(info," deg)"," 度）");
            return tr(loc.substr(0,i)) + info + (key.ends_with("spot.") ?
                " · 回车/A 传送，X/F7 删除地点。" : " · 回车/A 传送，X/F7/右方向键删除书签。");
        }
    }
    if (auto x=between("SCRIPTS ("," DISABLED)"); !x.empty()) {
        std::string v(x);
        replace(v," ACTIVE / "," 个已启用，");
        return "脚本（"+v+" 个已停用）";
    }
    if (auto x=between("Place .luau files in ",".");!x.empty()) {
        std::string v(x);
        replace(v," or install one from Import / Install Example Mod","，或从示例列表安装");
        return "请将 .luau 文件放到 "+v+"。";
    }
    if (key.starts_with("[ACTIVE] ") || key.starts_with("[DISABLED] ")) {
        std::string v(key);
        replace(v,"[ACTIVE] ","[已启用] ");
        replace(v,"[DISABLED] ","[已停用] ");
        replace(v,", >64 KB limit!", "，超出 64 KB 限制！");
        replace(v," - Enter/A: Disable | X/F7: Hot-Reload."," · 回车/A 停用，X/F7 热重载。");
        replace(v," - Enter/A: Enable & hot-load live."," · 回车/A 启用并立即加载。");
        return v;
    }
    if (auto x=between("Copies examples/"," into scripts/ to activate it live."); !x.empty())
        return "将示例 "+std::string(x)+" 复制到脚本目录并启用。";
    if (auto x=between(""," is already active in scripts/."); !x.empty()) return std::string(x)+" 已启用。";
    if (auto x=between(""," is already installed in scripts/.disabled/ - toggle it ON in Luau Scripts."); !x.empty())
        return std::string(x)+" 已安装，前往 Luau 脚本页面启用。";
    if (auto x=between("Radio Station: ",""); !x.empty()) {
        std::string v(x);
        replace(v," | Unlocked: "," · 已解锁：");
        replace(v,"OFF","关闭");
        return "电台："+v;
    }
    if (auto x=between("Wallet: ",""); !x.empty()) {
        std::string v(x);
        replace(v," | Bank: "," · 银行：");
        replace(v," | Stash: "," · 藏款：");
        return "钱包："+v;
    }
    if (key.ends_with(" items") && key.find(" menus / ")!=V::npos) {
        std::string v(key);
        replace(v," menus / "," 个菜单 / ");
        replace(v," items"," 项");
        return v;
    }
    for (V tag : {"Bank","Stash","Wallet"}) {
        if (key.find(tag)==V::npos) continue;
        if (key.starts_with("Reads your current CURRENCY_CASH")) return "读取所选账户的当前现金余额。";
        if (key.starts_with("Updates ") && key.find(" cash. Wallet limit:")!=V::npos)
            return "更新"+tr(tag)+"的现金。钱包限额为 100 万美元，超限时可减少或重设余额。";
        if (auto i=key.find(" a typed amount (");i!=V::npos) {
            const auto action=key.starts_with("Adds") ? "增加" : key.starts_with("Removes") ? "扣除" : "设置";
            return std::string(action)+tr(tag)+"的现金。允许输入美元符号和逗号，钱包上限为 100 万美元。";
        }
    }
    if (auto x=between("Active: ", ""); !x.empty()) {
        std::string v(x);
        replace(v," | Partner: "," · 同伴：");
        replace(v," | Lock: "," · 锁定：");
        replace(v," (TID "," (线程 ");
        return "当前："+v;
    }
    if (auto x=between("Requested graceful exit for "," (30s cooldown started)"); !x.empty())
        return "已请求结束"+tr(x)+"，进入 30 秒冷却。";
    if (auto x=between(""," fav"); num(x)) return std::string(x)+" 项收藏";
    if (auto x=between("Time Scale: ","x"); num(x)) return "时间倍率："+std::string(x)+" 倍";
    if (auto x=between(""," deg/s");num(x)) return std::string(x)+" 度/秒";
    if (auto x=between(""," deg");num(x)) return std::string(x)+" 度";
    if (auto x=between(""," km/h");num(x)) return std::string(x)+" 公里/小时";
    if (auto x=between("","m");num(x)) return std::string(x)+" 米";
    if (key.starts_with("INSPECT #")) return "查看物体 "+std::string(key.substr(8));
    if (auto x=between("Enter: Spawn right in front of you [","].");!x.empty()) return "回车在身前生成 ["+std::string(x)+"]。";
    if (auto x=between("Removes all "," tracked spawned objects.");num(x)) return "删除已记录的全部 "+std::string(x)+" 个物体。";
    if (auto x=between("LOADED WEATHER TYPES (",")");num(x)) return "已加载的天气类型（"+std::string(x)+"）";
    if (auto x=between("","% OK");!x.empty() && key.starts_with("[")) return std::string(x)+"% 正常";
    if (auto x=between("","% HIGH");!x.empty() && key.starts_with("[")) return std::string(x)+"% 偏高";
    if (key.starts_with("Weather 0x")) return "天气 "+std::string(key.substr(8));
    if (auto x=between("Current Profile (",")");!x.empty()) return "当前档案（"+tr(x)+"）";
    if (auto x=between(""," (disk save failed)");!x.empty()) return "保存到磁盘失败："+std::string(x);
    static constexpr std::pair<V,V> prefixes[] = {
        {"Could not send command for ", "无法发送命令："},
        {"Invalid vehicle model: ", "载具模型无效："},
        {"Cloning ", "正在复制："},
        {"Loading prop set: ", "正在加载物体方案："},
        {"Loading ", "正在加载："},
        {"Spawning ", "正在生成："},
        {"Weapon not loaded in build: ", "此版本未载入该装备："},
        {"Acquiring ", "正在获取："},
        {"Inventory rejected ", "物品栏拒绝接收："},
        {"Inventory did not confirm ", "物品栏未确认："},
        {"Refilled ammo for ", "已补充弹药："},
        {"Atmosphere: ", "环境预设："},
        {"Loading terrain for ", "正在加载地面："},
        {"Saved bookmark: ", "已保存书签："},
        {"Saved spot: ", "已保存地点："},
        {"Already playing as ", "当前已是："},
        {"Switched protagonist to ", "已切换主角："},
        {"Loaded preset: ", "已加载预设："},
        {"Cash Bucket: ", "资金账户："},
        {"Transfer Amount: ", "转账金额："},
        {"Transfer refused: ", "转账被拒绝："},
        {"Relationship: ", "关系值："},
        {"Relationship set to ", "关系值已设为："},
        {"Relationship apply sent ", "已发送关系设置："},
        {"Law exemption for ", "执法豁免时长："},
        {"Requested paint preset: ", "已请求车漆预设："},
        {"Installed mod part: ", "已安装改装件："},
        {"Removed mod part: ", "已拆除改装件："},
        {"License plate set to ", "车牌已设为："},
        {"Teleported forward ", "已向前传送："},
        {"Teleported up ", "已向上传送："},
        {"Scenario: ", "场景动作："},
        {"Deleted saved spot: ", "已删除保存地点："},
        {"Deleted bookmark: ", "已删除书签："},
        {"Free-Cam Speed: ", "自由镜头速度："},
        {"Radio Station: ", "电台："},
        {"Tuned vehicle radio: ", "已切换车载电台："},
        {"Weather: ", "天气："},
        {"PostFX ON: ", "已开启后期效果："},
        {"PostFX OFF: ", "已关闭后期效果："},
        {"Timecycle: ", "环境滤镜："},
        {"Time: ", "时间："},
        {"Missing: ", "缺少："},
        {"Examples available: ", "可用示例："},
        {"Saved loadout: ", "已保存配置："},
        {"Saved loadout (disk write failed): ", "配置已暂存，但写入磁盘失败："},
        {"Deleted loadout: ", "已删除配置："},
        {"Noclip Hotkey: ", "穿墙飞行快捷键："},
        {"Freecam Hotkey: ", "自由镜头快捷键："},
        {"Waypoint TP Hotkey: ", "导航点传送快捷键："},
        {"Heal & Repair Hotkey: ", "治疗和修复快捷键："},
        {"First-Person Hotkey: ", "第一人称快捷键："},
        {"Object model not valid in build: ", "当前版本中的物体模型无效："},
        {"Loading prop ", "正在加载物体："},
        {"Teleported to ", "已传送至："},
        {"Ground snap failed for ", "物体贴地失败："},
        {"Invalid or unshipped ped model: ", "模型无效或未发布："},
        {"Loading ped model ", "正在加载角色模型："},
        {"Model is not a valid ped: ", "不是有效的角色模型："},
        {"Spawning bodyguard: ", "正在生成保镖："},
        {"Deleted NPC: ", "已删除 NPC："},
        {"Select another style to replace: ", "请选择其他款式进行替换："},
        {"Unequipped: ", "已卸下："},
        {"Could not unequip: ", "无法卸下："},
        {"Equipped: ", "已穿戴："},
        {"Failed to equip ", "穿戴失败："},
        {"Story wardrobe unavailable for ", "当前角色无法使用剧情衣柜："},
        {"Unlocking & equipping: ", "正在解锁并穿戴："},
        {"Not currently worn: ", "当前未穿戴："},
        {"Failed to update wardrobe item: ", "更新衣柜物品失败："},
        {"Failed to unlock wardrobe item: ", "解锁衣柜物品失败："},
        {"Engine refused wardrobe grant: ", "无法获得衣柜物品："},
        {"Unlocked & equipped: ", "已解锁并穿戴："},
        {"Unlocked (equip failed): ", "已解锁，但穿戴失败："},
        {"Unlocked item (select again to equip): ", "已解锁，再次选择即可穿戴："},
        {"Copied outfit from ", "已复制穿搭，来源："},
        {"Applied preset outfit: ", "已应用穿搭预设："},
        {"Preset outfit not accepted: ", "穿搭预设不可用："},
        {"Item incompatible with ped: ", "物品与角色不兼容："},
        {"Nothing worn in slot: ", "该部位目前未穿戴物品："},
        {"Facial mood: ", "面部表情："},
        {"Anim dict not found in 1.0.2.1: ", "当前版本找不到动画字典："},
        {"Streaming anim dict ", "正在加载动画字典："},
        {"Playing anim: ", "正在播放动画："},
        {"Timed out loading anim dict ", "加载动画字典超时："},
        {"Anim Dict set: ", "动画字典已设为："},
        {"Anim Clip set: ", "动画片段已设为："},
        {"Anim: ", "动画："},
        {"Favorited: ", "已收藏："},
        {"Unfavorited: ", "已取消收藏："},
        {"Script not in 1.0.2.1 store: ", "此版本未找到该脚本："},
        {"Streaming script ", "正在加载脚本："},
        {"Timed out streaming mission script ", "任务脚本加载超时："},
        {"Script start returned no thread for ", "脚本未能启动线程："},
        {"Custom stage hash set: ", "自定义阶段哈希值："},
        {"Active vehicle: ","当前载具："},
        {"Active vehicle 64-bit MurmurHash3 model key: ","载具模型哈希值（64 位）："},
        {"Open Object Inspector for ","查看物体："},
        {"Refused symlinked or non-directory scripts path: ","脚本目录无效或为符号链接："},
        {"Spawn preset: ","生成预设："},
        {"Spawn verified preset: ","生成预设："},
        {"LOADED (","已加载（"},
    };
    for (const auto& [from,to] : prefixes) {
        if (key.starts_with(from) && key.size()>from.size()) return std::string(to)+tr(key.substr(from.size()));
    }
    if (auto x=between("Touches last-write timestamp of ", " so vise-luau.asi immediately reloads it in place."); !x.empty())
        return "更新脚本时间戳并立即重载："+std::string(x);
    if (auto x=between("Law exemption for ", "s");num(x)) return "执法豁免时长："+std::string(x)+" 秒";
    if (auto x=between(""," (slots full?)");!x.empty() && x.starts_with("Inventory rejected "))
        return "物品栏拒绝接收："+std::string(x.substr(19))+"（槽位可能已满）";
    if (auto x=between("Added ", " to Favorites");!x.empty()) return "已收藏："+tr(x);
    if (auto x=between("Removed ", " from Favorites");!x.empty()) return "已取消收藏："+tr(x);
    if (auto x=between("Enable ", " first to hot-reload");!x.empty()) return "请先启用 "+std::string(x)+"，再进行热重载。";
    if (auto x=between("Brought ", " to you");!x.empty()) return "已移至身边："+tr(x);
    if (auto x=between("Placed ", " on ground");!x.empty()) return "已放到地面："+tr(x);
    if (auto x=between("Attached ", " to player");!x.empty()) return "已附着到玩家："+tr(x);
    if (auto x=between("Deleted ", " spawned object(s)");num(x)) return "已删除 "+std::string(x)+" 个物体";

    // v0.6.0-v0.9.0 dynamic templates (Prop Catalog, Factory Versions, Story Flow,
    // Bodyguard Animals, My Garage, Saved Prop Sets, Training & Fitness, Key Bindings, Add-ons).
    if (key.ends_with(" | Enter to spawn.")) {
        const auto head = key.substr(0, key.size() - std::string_view(" | Enter to spawn.").size());
        if (const auto sep = head.find(" | "); sep != V::npos) {
            return tr(head.substr(0, sep)) + " · " + std::string(head.substr(sep + 3)) + " · 回车生成。";
        }
        return tr(head) + " · 回车生成。";
    }
    if (auto x = between("", " | Spawn this factory preset. The picture shows the base model."); !x.empty()) {
        return std::string(x) + " · 生成此原厂预设（预览图显示基础车型）。";
    }
    if (auto x = between("", " | Choose a factory preset."); !x.empty()) {
        return std::string(x) + " · 选择原厂预设。";
    }
    if (key.ends_with("].")) {
        constexpr V bg_named = " | Enter to spawn '";
        constexpr V bg_as = "' as bodyguard [";
        if (const auto i = key.find(bg_named); i != V::npos) {
            const auto name_start = i + bg_named.size();
            if (const auto j = key.find(bg_as, name_start); j != V::npos) {
                const auto id = key.substr(0, i);
                const auto name = key.substr(name_start, j - name_start);
                const auto hash = key.substr(j + bg_as.size(), key.size() - (j + bg_as.size()) - 2);
                return std::string(id) + " · 回车将“" + tr(name) + "”生成为保镖 [" + std::string(hash) + "]。";
            }
        }
    }
    if (key.starts_with("Chapter ") || key.starts_with("CHAPTER ")) {
        const auto rest = key.substr(8);
        const auto slash = rest.find(" / ");
        if (slash != V::npos && num(rest.substr(0, slash))) {
            const auto chap = rest.substr(0, slash);
            const auto tail = rest.substr(slash + 3);
            const auto pipe = tail.find(" | ");
            const auto cat = pipe == V::npos ? tail : tail.substr(0, pipe);
            auto cat_zh = [](V c) -> std::string {
                if (c == "Story") return "主线";
                if (c == "Character") return "角色";
                if (c == "Task") return "任务";
                if (c == "Contact") return "联系人";
                return std::string(c);
            }(cat);
            std::string out = "第 " + std::string(chap) + " 章 / " + cat_zh;
            if (pipe != V::npos) {
                std::string meta(tail.substr(pipe + 3));
                for (auto p = meta.find(" | "); p != std::string::npos; p = meta.find(" | ", p)) {
                    meta.replace(p, 3, " · ");
                }
                out += " · " + meta;
            }
            return out;
        }
        if (num(rest)) return "第 " + std::string(rest) + " 章";
    }
    if (key.find(" Marks this node complete. Press twice within 3 seconds to confirm.") != V::npos) {
        std::string v(key);
        replace(v, "Skipping Meet the Heders can leave Lorena's BuckMe payee missing and block the Halifax quest. ",
                "跳过“Meet the Heders”可能导致 Lorena 的 BuckMe 收款人缺失并卡住 Halifax 任务。");
        replace(v, "Skipping missions can skip side-task setup. Skipping Meet the Heders can break Send money to Lorena and the Halifax quest.",
                "跳过任务可能会跳过支线前置；跳过“Meet the Heders”可能影响给 Lorena 转账与 Halifax 任务。");
        replace(v, " Marks this node complete. Press twice within 3 seconds to confirm. Requires free roam. Use a separate save slot.",
                "将该节点标记为完成。3 秒内按两次确认，需处于自由探索状态，请使用独立存档位。");
        replace(v, " Marks this node complete. Press twice within 3 seconds to confirm. Use a separate save slot.",
                "将该节点标记为完成。3 秒内按两次确认，请使用独立存档位。");
        replace(v, " Content ID: ", " 内容 ID：");
        return v;
    }
    if (key.starts_with("CH ") && num(key.substr(3))) {
        return "第 " + std::string(key.substr(3)) + " 章";
    }
    if (key.starts_with("STORY FLOW / CHAPTER ") && num(key.substr(21))) {
        return "剧情流程 / 第 " + std::string(key.substr(21)) + " 章";
    }
    if (key.starts_with("FLOW NODE 0x")) {
        return "剧情节点 " + std::string(key.substr(10));
    }
    if (key.starts_with("Flow node 0x")) {
        return "剧情节点 " + std::string(key.substr(10));
    }
    if (key.starts_with("ACTIVE STORY NODE / ")) {
        return "活跃剧情节点 / " + tr(key.substr(20));
    }
    if (auto x = between("Active story graph node ", " (unnamed in catalog)."); !x.empty()) {
        return "活跃剧情图节点 " + std::string(x) + "（目录未命名）。";
    }
    if (auto x = between("SAVED GARAGE (", ")"); !x.empty()) {
        return "我的车库 (" + std::string(x) + ")";
    }
    if (auto x = between("ALL BODYGUARD NPCS (", ")  [/ SEARCH]"); num(x)) {
        return "全部保镖 NPC (" + std::string(x) + ")  [/ 搜索]";
    }
    if (auto x = between("SCRIPT STAGES (", ")  [/ SEARCH]"); num(x)) {
        return "脚本阶段 (" + std::string(x) + ")  [/ 搜索]";
    }
    if (key.ends_with(")  [/ SEARCH]")) {
        constexpr V mid = " BODYGUARDS (";
        if (const auto i = key.find(mid); i != V::npos && i > 0) {
            const auto count = key.substr(i + mid.size(), key.size() - (i + mid.size()) - 13);
            if (num(count)) {
                return tr(key.substr(0, i)) + "保镖 (" + std::string(count) + ")  [/ 搜索]";
            }
        }
    }
    if (auto x = between("Browse & search ", " models to spawn as bodyguards."); !x.empty()) {
        if (const auto sp = x.find(' '); sp != V::npos && num(x.substr(0, sp))) {
            return "浏览并搜索 " + std::string(x.substr(0, sp)) + " 个" + tr(x.substr(sp + 1)) + "模型以生成保镖。";
        }
    }
    if (auto x = between("Search all ", " named GTA VI peds & animals and spawn any as your loyal bodyguard."); num(x)) {
        return "搜索全部 " + std::string(x) + " 个 GTA VI 命名角色与动物并生成为保镖。";
    }
    if (auto x = between("", " props"); num(x)) {
        return std::string(x) + " 个物体";
    }
    if (auto x = between("", " | RUN"); !x.empty()) {
        return std::string(x) + " · 运行中";
    }
    if (auto x = between("", " | PAUSED"); !x.empty()) {
        return std::string(x) + " · 已暂停";
    }
    if (auto x = between("", ": Strength, Cardio, and Focus set to level 4"); !x.empty()) {
        return tr(x) + "：力量、体能与专注均已设为 4 级";
    }
    if (auto x = between("", ": training is already maxed out"); !x.empty()) {
        return tr(x) + "：训练等级已全部满级";
    }
    if (auto x = between("", " Live Ped Health"); !x.empty()) {
        return tr(x) + " 实时生命值";
    }
    if (auto x = between("", " (whole number):"); !x.empty()) {
        return tr(x) + "（整数）：";
    }
    if (key.find("When: ") != V::npos && key.find("Row id: ") != V::npos) {
        std::string v(key);
        replace(v, "Unavailable: this row is not on its page right now. The binding is kept and works again if the row comes back. ",
                "不可用：该选项当前不在页面上，绑定已保留并在恢复显示后重新生效。");
        replace(v, "Conflict: this key is now also the menu key or a Quick Hotkey. ",
                "冲突：该按键当前也是菜单键或快捷热键。");
        replace(v, "When: Always", "生效条件：始终生效");
        replace(v, "When: On foot only", "生效条件：仅步行");
        replace(v, "When: In a vehicle only", "生效条件：仅在载具中");
        replace(v, ". Enter cycles Always / On foot only / In a vehicle only. Secondary (F7, X / Square) removes this binding. Row id: ",
                "。回车切换 始终生效 / 仅步行 / 仅在载具中；副键（F7、X / 方块）移除此绑定。选项 ID：");
        return v;
    }
    if (key.ends_with(" | Foot")) {
        return std::string(key.substr(0, key.size() - 7)) + " · 步行";
    }
    if (key.ends_with(" | Vehicle")) {
        return std::string(key.substr(0, key.size() - 10)) + " · 载具";
    }
    if (key.ends_with(" | N/A")) {
        return std::string(key.substr(0, key.size() - 6)) + " · 不可用";
    }
    if (auto x = between("", " / Spawn and enter"); !x.empty()) {
        return std::string(x) + " / 生成并进入";
    }
    if (auto x = between("", " / Spawn"); !x.empty()) {
        return std::string(x) + " / 生成";
    }
    if (auto x = between("Check registration / ", ""); !x.empty()) {
        return "检查注册状态 / " + std::string(x);
    }
    if (auto x = between("", " registered"); !x.empty() && x.find(' ') == V::npos) {
        return std::string(x) + " 已注册";
    }
    if (auto x = between("", " missing from native registry"); !x.empty()) {
        return std::string(x) + " 未在原生注册表中";
    }
    if (auto x = between("Story Flow refreshed (", ")"); !x.empty()) {
        std::string v(x);
        replace(v, " active", " 个活跃");
        return "剧情流程已刷新（" + v + "）";
    }
    static constexpr std::pair<V, V> extra_prefixes[] = {
        {"Key binding removed: ", "已移除按键绑定："},
        {"Key binding unavailable: ", "按键绑定不可用："},
        {"Not bound: ", "未绑定按键："},
        {"Saved vehicle: ", "已保存载具："},
        {"Deleted garage vehicle: ", "已删除车库载具："},
        {"Renamed to ", "已重命名为："},
        {"Saved prop set: ", "已保存物体方案："},
        {"Deleted prop set: ", "已删除物体方案："},
        {"Loading prop set: ", "正在加载物体方案："},
        {"Invalid prop in set: ", "方案中存在无效物体："},
        {"Story Flow queued for ", "已排队跳转剧情节点："},
        {"Story Flow pass queued for ", "已排队跳过剧情节点："},
        {"Press again within 3s to skip/pass ", "3 秒内再按一次以跳过剧情节点："},
        {"Streamed packs refreshed: ", "已刷新流式动作包："},
        {"Anim did not start: ", "动画未能播放："},
        {"BuckMe deposited ", "BuckMe 已存入 "},
        {"Transferred ", "已转账 "},
    };
    for (const auto& [from, to] : extra_prefixes) {
        if (key.starts_with(from) && key.size() > from.size()) {
            return std::string(to) + tr(key.substr(from.size()));
        }
    }
    constexpr V ped = "ped.label.";
    if (key.starts_with(ped)) {
        const auto id = key.substr(ped.size());
        const auto& table = builtin_zh_cn_table();
        auto text = id;
        while (!text.empty()) {
            const auto pos = text.find('_');
            const auto word = text.substr(0, pos);
            if (word.size() >= 3) {
                if (auto it = table.find("ped.role." + std::string(word)); it != table.end()) {
                    // Model IDs distinguish variants sharing the same role.
                    return std::string(it->second) + " · " + std::string(id);
                }
            }
            if (pos == V::npos) break;
            text.remove_prefix(pos + 1);
        }
        return std::string(id);
    }
    // Resolve whole noun phrases first; leave opaque product names and model
    // strings intact. Only the matching catalogue supplies this private key.
    if (key.starts_with("poi.label.") || key.starts_with("wardrobe.label.")) {
        const bool poi = key.starts_with("poi.label.");
        const auto text = key.substr(poi ? 10 : 15);
        const std::string prefix = poi ? "poi.word." : "wardrobe.word.";
        const auto& table = builtin_zh_cn_table();
        auto phrase = [&](V s) {
            std::string out;
            while (!s.empty()) {
                if (s.front()==' ') { out+=' '; s.remove_prefix(1); continue; }
                auto end=s.find(' ');
                const auto first=end;
                for (int i=1;i<5 && end!=V::npos;++i) end=s.find(' ',end+1);
                bool translated=false;
                for (;;) {
                    const auto token=s.substr(0,end);
                    const auto it=table.find(prefix+std::string(token));
                    if (it!=table.end()) {
                        out+=it->second;
                        s.remove_prefix(token.size());
                        translated=true;
                        break;
                    }
                    if (end==first || end==0) break;
                    end=s.rfind(' ',end==V::npos ? V::npos : end-1);
                    if (end==V::npos) break;
                }
                if (!translated) {
                    const auto word=s.substr(0,first);
                    out+=word;
                    s.remove_prefix(word.size());
                }
            }
            return out;
        };
        if (poi) {
            auto split=text.find(" - ");
            if (split!=V::npos) return phrase(text.substr(0,split))+" · "+phrase(text.substr(split+3));
            return phrase(text);
        }
        const auto variant = text.ends_with(")") ? text.rfind(" (") : V::npos;
        std::string result=phrase(text.substr(0,variant));
        if (variant!=V::npos)
            result+="（"+phrase(text.substr(variant+2,text.size()-variant-3))+"）";
        return result;
    }
    constexpr V scene = "scene.label.";
    if (key.starts_with(scene)) {
        auto words = key.substr(scene.size());
        std::string result;
        while (!words.empty()) {
            auto pos=words.find(' ');
            auto word=words.substr(0,pos);
            bool colon=word.ends_with(":");
            if (colon) word.remove_suffix(1);
            const auto& table=builtin_zh_cn_table();
            const auto it=table.find("scene.word."+std::string(word));
            if (it==table.end()) result += word;
            else result += it->second;
            if (colon) result += "：";
            if (pos==V::npos) break;
            words.remove_prefix(pos+1);
        }
        return result;
    }
    if (key.starts_with("prop.model.")) {
        const auto& table = builtin_zh_cn_table();
        if (const auto it = table.find(key); it != table.end()) {
            return std::string(it->second);
        }
        return {};
    }
    constexpr V prop_prefix = "prop.label.";
    if (key.starts_with(prop_prefix)) {
        const auto& table = builtin_zh_cn_table();
        const auto to_lower = [](V sv) {
            std::string out(sv);
            for (char& c : out) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
            }
            return out;
        };
        const auto to_title = [](V sv) {
            std::string out(sv);
            for (std::size_t idx = 0; idx < out.size(); ++idx) {
                char& c = out[idx];
                if (idx == 0 && c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
                else if (idx > 0 && c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
            }
            return out;
        };
        const auto format_metric_dim = [&](V sv) -> std::string {
            const std::string low = to_lower(sv);
            if (low.find('m') == std::string::npos) return {};
            bool has_digit = false;
            for (char c : low) {
                if (c >= '0' && c <= '9') has_digit = true;
                else if (c != 'm' && c != 'x') return {};
            }
            if (!has_digit) return {};
            // Reject single-segment leading-zero variant codes such as "08M" (next to "08N").
            if (low.find('x') == std::string::npos && low.size() >= 3 && low[0] == '0' && low.back() == 'm') {
                return {};
            }
            std::string formatted;
            std::size_t start = 0;
            while (start <= low.size()) {
                const auto x = low.find('x', start);
                const auto seg = V(low).substr(start, x == std::string::npos ? V::npos : x - start);
                const auto mpos = seg.find('m');
                if (mpos == V::npos || seg.find('m', mpos + 1) != V::npos) return {};
                const auto whole = seg.substr(0, mpos);
                const auto frac = seg.substr(mpos + 1);
                if (whole.empty() && frac.empty()) return {};
                if (!formatted.empty()) formatted += "×";
                formatted += whole.empty() ? std::string("0") : std::string(whole);
                if (!frac.empty()) {
                    formatted += ".";
                    formatted += frac;
                }
                if (x == std::string::npos) break;
                start = x + 1;
            }
            formatted += "米";
            return formatted;
        };
        const auto is_variant_code = [&](V sv) -> bool {
            if (sv.empty() || !(sv[0] >= '0' && sv[0] <= '9')) return false;
            if (!format_metric_dim(sv).empty()) return false;
            std::size_t idx = 0;
            while (idx < sv.size() && sv[idx] >= '0' && sv[idx] <= '9') ++idx;
            if (sv.size() - idx > 2) return false;
            for (; idx < sv.size(); ++idx) {
                const char c = sv[idx];
                if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
            }
            return true;
        };
        const auto is_alpha_only = [](V sv) -> bool {
            if (sv.empty()) return false;
            for (char c : sv) {
                if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
            }
            return true;
        };

        std::vector<V> toks;
        {
            V rem = key.substr(prop_prefix.size());
            while (!rem.empty()) {
                while (!rem.empty() && rem.front() == ' ') rem.remove_prefix(1);
                if (rem.empty()) break;
                const auto sp = rem.find(' ');
                toks.push_back(rem.substr(0, sp));
                if (sp == V::npos) break;
                rem.remove_prefix(sp + 1);
            }
        }
        if (toks.empty()) return {};

        std::vector<std::string> low_toks;
        low_toks.reserve(toks.size());
        bool directional_ctx = false;
        for (V t : toks) {
            auto low = to_lower(t);
            if (low == "door" || low == "gate" || low == "fence" || low == "fencetech" ||
                low == "barrier" || low == "window" || low == "curtain" || low == "shutter" ||
                low == "stair" || low == "stairs" || low == "wall" || low == "railing" ||
                low == "rail" || low == "cabinet" || low == "sofa" || low == "counter" ||
                low == "ramp" || low == "sign" || low == "awning" || low == "hedge" ||
                low == "bench" || low == "shelf" || low == "bridge" || low == "curb" ||
                low == "kerb" || low == "guardrail" || low == "barricade" || low == "panel" ||
                low == "frame" || low == "corner" || low == "blind" || low == "blinds" ||
                low == "balcony" || low == "canopy" || low == "r") {
                directional_ctx = true;
            }
            low_toks.push_back(std::move(low));
        }

        // Priority 1: Exact official base-title match ("prop.exact.<base>"), preserving trailing variant/side.
        {
            std::size_t base_end = toks.size();
            std::string trailing_side;
            std::vector<V> trailing_codes;
            while (base_end > 0) {
                const V t = toks[base_end - 1];
                const auto& lt = low_toks[base_end - 1];
                if (is_variant_code(t)) {
                    trailing_codes.push_back(t);
                    --base_end;
                } else if (trailing_side.empty() && (lt == "l" || lt == "r") &&
                           (directional_ctx || !trailing_codes.empty())) {
                    trailing_side = (lt == "l") ? "（左）" : "（右）";
                    --base_end;
                } else {
                    break;
                }
            }
            if (base_end > 0) {
                std::string base_key = "prop.exact.";
                for (std::size_t i = 0; i < base_end; ++i) {
                    if (i > 0) base_key.push_back(' ');
                    base_key += low_toks[i];
                }
                if (const auto it = table.find(base_key); it != table.end()) {
                    std::string out(it->second);
                    out += trailing_side;
                    for (auto rit = trailing_codes.rbegin(); rit != trailing_codes.rend(); ++rit) {
                        out.push_back(' ');
                        out.append(*rit);
                    }
                    return out;
                }
            }
        }

        const auto lookup_single = [&](std::size_t idx, std::string& out_val) -> bool {
            const std::string& low = low_toks[idx];
            if (const auto it = table.find("prop.word." + low); it != table.end()) {
                out_val = std::string(it->second);
                return true;
            }
            // Fallback to existing curated wardrobe / scene / poi dictionaries (TitleCase keys).
            const std::string titled = to_title(toks[idx]);
            for (V ns : {V("wardrobe.word."), V("scene.word."), V("poi.word.")}) {
                if (const auto it = table.find(std::string(ns) + titled); it != table.end()) {
                    out_val = std::string(it->second);
                    return true;
                }
            }
            // Singular fallback for simple English plurals.
            if (low.size() >= 4 && low.back() == 's') {
                std::string sing = low.substr(0, low.size() - 1);
                if (const auto it = table.find("prop.word." + sing); it != table.end()) {
                    out_val = std::string(it->second);
                    return true;
                }
                if (low.ends_with("es") && low.size() >= 5) {
                    sing = low.substr(0, low.size() - 2);
                    if (const auto it = table.find("prop.word." + sing); it != table.end()) {
                        out_val = std::string(it->second);
                        return true;
                    }
                }
                if (low.ends_with("ies") && low.size() >= 5) {
                    sing = low.substr(0, low.size() - 3) + "y";
                    if (const auto it = table.find("prop.word." + sing); it != table.end()) {
                        out_val = std::string(it->second);
                        return true;
                    }
                }
            }
            // Single-letter directional / size / variant suffixes.
            if (low == "l") { out_val = directional_ctx ? "（左）" : "大号"; return true; }
            if (low == "r") { out_val = "（右）"; return true; }
            if (low == "m") { out_val = "中号"; return true; }
            if (low == "s") { out_val = "小号"; return true; }
            if (low == "w") { out_val = "宽版"; return true; }
            if (low == "n") { out_val = "窄版"; return true; }
            if (low == "a" || low == "b" || low == "c" || low == "d") {
                out_val = " " + std::string(toks[idx]);
                return true;
            }
            // Route / highway / numbered-noun splits (e.g. ramp1 -> 匝道1, us24 -> 24号国道).
            {
                std::size_t split = low.size();
                while (split > 0 && low[split - 1] >= '0' && low[split - 1] <= '9') --split;
                if (split > 0 && split < low.size() && is_alpha_only(V(low).substr(0, split))) {
                    const V stem = V(low).substr(0, split);
                    const V digits_part = V(low).substr(split);
                    if (stem == "us") { out_val = std::string(digits_part) + "号国道"; return true; }
                    if (stem == "sr") { out_val = std::string(digits_part) + "号州道"; return true; }
                    if (stem == "int") { out_val = std::string(digits_part) + "号州际公路"; return true; }
                    if (stem == "ky") { out_val = std::string(digits_part) + "号群岛公路"; return true; }
                    if (const auto it = table.find("prop.word." + std::string(stem)); it != table.end()) {
                        out_val = std::string(it->second) + std::string(digits_part);
                        return true;
                    }
                }
            }
            return false;
        };

        std::string out;
        const auto append_piece = [&](std::string_view piece) {
            if (piece.empty()) return;
            const auto is_alnum_ascii = [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            };
            if (!out.empty() && is_alnum_ascii(out.back()) && is_alnum_ascii(piece.front())) {
                out.push_back(' ');
            }
            out.append(piece);
        };
        std::size_t i = 0;
        while (i < toks.size()) {
            if (auto dim = format_metric_dim(toks[i]); !dim.empty()) {
                if (!out.empty() && out.back() != ' ') out.push_back(' ');
                out += dim;
                ++i;
                continue;
            }
            if (is_variant_code(toks[i])) {
                if (!out.empty() && out.back() != ' ') out.push_back(' ');
                out.append(toks[i]);
                ++i;
                continue;
            }
            bool matched = false;
            const std::size_t max_len = std::min<std::size_t>(4u, toks.size() - i);
            for (std::size_t len = max_len; len >= 2u; --len) {
                bool valid_window = true;
                std::string phrase = "prop.word.";
                for (std::size_t k = 0; k < len; ++k) {
                    if (is_variant_code(toks[i + k]) || !format_metric_dim(toks[i + k]).empty()) {
                        valid_window = false;
                        break;
                    }
                    if (k > 0) phrase.push_back(' ');
                    phrase += low_toks[i + k];
                }
                if (!valid_window) continue;
                if (const auto it = table.find(phrase); it != table.end()) {
                    append_piece(it->second);
                    i += len;
                    matched = true;
                    break;
                }
            }
            if (matched) continue;

            std::string single;
            if (lookup_single(i, single)) {
                append_piece(single);
            } else {
                if (!out.empty() && out.back() != ' ') out.push_back(' ');
                out.append(toks[i]);
            }
            ++i;
        }
        // Trim any leading/trailing spaces produced by silenced prefix markers.
        while (!out.empty() && out.front() == ' ') out.erase(out.begin());
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }
    return {};
}


std::string translate_zh_cn_dynamic(std::string_view key) {
    if (auto extra=zh_menu_fields(key); !extra.empty()) return extra;
    const auto localized = [](std::string_view part) {
        const auto& catalog = builtin_zh_cn_table();
        const auto it = catalog.find(part);
        return std::string(it == catalog.end() ? part : it->second);
    };

    // Badges are computed independently of menu labels. Match only numeric values.
    const auto digits = [](std::string_view n) {
        return !n.empty() && n.find_first_not_of("0123456789") == std::string_view::npos;
    };
    const auto number = key.substr(0, key.find(' '));
    if (key.starts_with("Outfit 0x")) return "套装 " + std::string(key.substr(7));
    // Keep names, hashes and numbers as data. Only match a complete menu template.
    if (digits(number)) {
        const auto tail = key.substr(number.size());
        if (tail == " peds") return std::string(number) + " 个模型";
        if (tail == " slots") return std::string(number) + " 个部位";
        if (tail == " owned") return "已拥有 " + std::string(number) + " 件";
        if (tail == " cats") return std::string(number) + " 类";
    }
    enum class Field { Raw, Count, Label };
    struct Pattern { std::string_view before, after, left, right; Field field; };
    static constexpr Pattern patterns[] = {
        {"MODEL CHANGER (", " PEDS)", "切换模型（", " 个模型）", Field::Count},
        {"QUICK PICKS (", " FAVORITES)", "精选模型（", " 个）", Field::Count},
        {"Search across all ", " named GTA VI peds & animals using the / search bar - Enter to morph.", "按 / 搜索全部 ", " 个角色和动物模型，按回车切换。", Field::Count},
        {"Frog, Gator, Shark, Dog, Cat, Birds, Wildlife & more (", " animals) - Enter to morph!", "青蛙、短吻鳄、鲨鱼、猫狗、鸟类等，共 ", " 种动物。按回车切换。", Field::Count},
        {"Verified model '", "] - Enter to morph.", "已验证的模型：‘", "]，按回车切换。", Field::Raw},
        {"Filter ", " (/ or Ctrl+F)", "筛选", "（/ 或 Ctrl+F）", Field::Label},
        {"Ped archetype name: ", ").", "角色模型：", ")。", Field::Raw},
        {"64-bit GTA VI 1.0.2.1 model hash for ", ".", "模型哈希值（64 位）：", "。", Field::Raw},
        {"Last scanned distance (", ").", "上次扫描：距离 ", "。", Field::Raw},
        {"Morph into ", ") and copy their exact outfit.", "变为", ")，并复制其穿搭。", Field::Raw},
        {"Morph into ", " using its default ped appearance.", "变为", "，使用该模型的默认外观。", Field::Raw},
        {"Safely warps you right behind ", " (saves Undo Last Teleport).", "传送至", "身后，可撤销此次传送。", Field::Raw},
        {"Moves ", " directly in front of you facing your character.", "将", "带到你面前，面向你的角色。", Field::Raw},
        {"Restores ", " to max health and cleans blood & wetness.", "为", "恢复全部生命值，清除血迹并擦干。", Field::Raw},
        {"Spawns a copy of ", " via the 1.0.2.1 TLS task spawner and recruits them into your bodyguard squad.", "复制", "并将其招募为保镖。", Field::Raw},
        {"Deletes ", " from the world (refuses to delete player ped, preserved protagonist, or partner).", "删除", "。玩家、保留的主角及同伴不会被删除。", Field::Raw},
        {"Morph into live CModelInfo ped ", ".", "切换为已加载的模型 ", "。", Field::Raw},
        {"Enter: Equip (auto-unlocks if unowned) | Right / F7: Unequip [", "].", "回车穿戴并自动解锁，右方向键或 F7 卸下 [", "]。", Field::Raw},
        {"Apply live COutfitManager preset ", " via _SET_PRESET_OUTFIT_FOR_PED.", "应用已加载的穿搭预设 ", "。", Field::Raw},
        {"Enter: Equip on player | Right / F7 / X: Remove item (", ").", "回车穿戴，右方向键、F7 或 X 卸下（", "）。", Field::Raw},
        {"Item 0x", "", "物品 0x", "", Field::Raw},
        {"Binary-verified 1.0.2.1 Jason protagonist model (MM3-64 ", ").", "已验证的杰森主角模型（", "）。", Field::Raw},
        {"Binary-verified 1.0.2.1 Lucia protagonist model (MM3-64 ", ").", "已验证的露西娅主角模型（", "）。", Field::Raw},
        {"Binary-verified 1.0.2.1 hardcoded protagonist ped model (predicate ", ").", "已验证的主角原型（", "）。", Field::Raw},
        {"Binary-verified 1.0.2.1 wildlife ped archetype (PSO init ", ").", "已验证的野生动物模型（", "）。", Field::Raw},
    };
    for (const auto& p : patterns) {
        if (!key.starts_with(p.before) || !key.ends_with(p.after) ||
            key.size() <= p.before.size() + p.after.size()) continue;
        const auto field = key.substr(p.before.size(), key.size() - p.before.size() - p.after.size());
        if (p.field == Field::Count && !digits(field)) continue;
        if (p.field == Field::Label && !builtin_zh_cn_table().contains(field)) continue;
        auto value = p.field == Field::Label ? localized(field) : std::string(field);
        const auto replace = [&](std::string_view from, std::string_view to) {
            if (const auto pos = value.find(from); pos != std::string::npos)
                value.replace(pos, from.size(), to);
        };
        if (p.before == "Last scanned distance (") replace(") and health (HP ", "，生命值 ");
        if (p.before == "Verified model '") replace("' [", "’ [");
        return std::string(p.left) + value + std::string(p.right);
    }
    if (key.starts_with("Browse ")) {
        const bool model = key.starts_with("Browse & search ");
        const std::string_view start = model ? "Browse & search " : "Browse ";
        const std::string_view sep = model ? " named " : " ";
        const std::string_view ending = model ? " ped models." : " item(s) - Enter to equip, Right/F7 to unequip.";
        const auto pos = key.find(sep, start.size());
        if (pos != std::string_view::npos && key.ends_with(ending) &&
            pos + sep.size() < key.size() - ending.size()) {
            const auto count = key.substr(start.size(), pos - start.size());
            const auto category = key.substr(pos + sep.size(), key.size() - ending.size() - pos - sep.size());
            if (digits(count)) return "浏览“" + localized(category) + "”中的 " + std::string(count) +
                (model ? " 个模型，可按名称搜索。" : " 件物品。回车穿戴，右方向键或 F7 卸下。");
        }
    }
    if (key.ends_with("].")) {
        for (const std::string_view marker : {" | Enter to morph [", " | Enter: Equip | Right / F7: Unequip ["}) {
            if (const auto pos = key.find(marker); pos != std::string_view::npos)
                return localized(key.substr(0, pos)) +
                    (marker == " | Enter to morph [" ? " · 回车切换模型 [" : " · 回车穿戴，右方向键或 F7 卸下 [") +
                    std::string(key.substr(pos + marker.size(), key.size() - pos - marker.size() - 1)) + "。";
        }
    }
    if (key.starts_with("Removes worn ") && key.ends_with("]")) {
        if (const auto pos = key.rfind(" [0x"); pos != std::string_view::npos)
            return localized(key.substr(0, pos)) + std::string(key.substr(pos));
    }
    if (const auto hp = key.find("m | HP "); hp != std::string_view::npos && hp > 0 &&
        key.substr(0, hp).find_first_not_of("0123456789.") == std::string_view::npos)
        return std::string(key.substr(0, hp)) + " 米 · 生命值 " + std::string(key.substr(hp + 7));
    if (key.starts_with("Distance: ") && key.ends_with(" - Select to Inspect / Quick Actions.")) {
        auto text = std::string(key.substr(10, key.size() - 10 - std::string_view(" - Select to Inspect / Quick Actions.").size()));
        if (auto pos = text.find(" | HP: "); pos != std::string::npos) text.replace(pos, 7, " · 生命值：");
        if (auto pos = text.find(" | Model: "); pos != std::string::npos) text.replace(pos, 10, " · 模型：");
        return "距离：" + text + "。选择后查看详情或快捷操作。";
    }
    if (digits(number)) {
        const auto tail = key.substr(number.size());
        if (tail == " Weapons" || tail == " Weapon") return std::string(number) + " 件武器";
        if (tail == " Presets" || tail == " Preset") return std::string(number) + " 个预设";
        if (tail == " Saved") return "已保存 " + std::string(number) + " 件";
        if (tail == " (Default)") return std::string(number) + "（默认）";
        if (tail.starts_with(" + Saved (") && tail.ends_with(")") && digits(tail.substr(10, tail.size()-11)))
            return std::string(number) + " 个预设 + 已存 " + std::string(tail.substr(10,tail.size()-11)) + " 件";
    }
    if (key.starts_with("Loadout ready: ") && key.ends_with(" weapons)")) {
        const auto pos = key.rfind(" (");
        if (pos != std::string_view::npos && pos >= 15 && pos+11 <= key.size())
            return "套装已就绪：" + localized(key.substr(15,pos-15)) + "（" +
                   std::string(key.substr(pos+2,key.size()-pos-11)) + " 件武器）";
    }
    if (key.starts_with("Saved weapon loadout (") && key.ends_with(")")) {
        const auto n = key.substr(22);
        const auto count = n.substr(0,n.find(' '));
        if (digits(count)) return "已保存武器套装（" + std::string(count) + " 件）";
    }
    for (const auto& [prefix, zh] : {std::pair{"Loadout processed: ", "已处理套装："},
            {"Longarm Carry Limit: ", "长枪携带上限："}, {"Acquired & equipped ", "已获取并装备："},
            {"Explosion: ", "爆炸效果："}, {"Detonated: ", "已触发："}}) {
        if (key.starts_with(prefix)) return zh + localized(key.substr(std::string_view(prefix).size()));
    }
    if (key.starts_with("Damage Multiplier: ")) {
        auto value = key.substr(19);
        const auto cut = value.find(" (One-Hit Kill ON)");
        return "伤害倍数：" + std::string(value.substr(0,cut)) +
               (cut == std::string_view::npos ? "" : "（一击必杀已开启）");
    }
    constexpr std::string_view acquire = "Acquires (or equips if owned) '";
    constexpr std::string_view via = "' via Scarlett inventory transaction.";
    if (key.starts_with(acquire) && key.ends_with(via) && key.size() > acquire.size()+via.size())
        return "获取“" + localized(key.substr(acquire.size(), key.size()-acquire.size()-via.size())) + "”，若已拥有则直接装备。";
    if (key.starts_with("Spawn '") && key.ends_with("stars/unstars."))
        return "生成载具 " + std::string(key.substr(7, key.find("'",7)-7)) + "。左右键、F7 或手柄 X 键可切换收藏。";
    if (key.starts_with("Spawn '") && key.ends_with("stars/unstars the base model."))
        return "按原厂预设生成 " + std::string(key.substr(7,key.find("'",7)-7)) + "。左右键、F7 或手柄 X 键可收藏基础车型。";
    if (key.starts_with("Filter all ") && key.ends_with("type, or favorites."))
        return "按首字母、品牌、类型或收藏状态筛选全部载具配置。";
    for (const auto& [prefix, zh] : {std::pair{"Starred ", "已收藏："}, {"Unstarred ", "已取消收藏："},
            {"Equipped ", "已装备："}, {"Equip requested for ", "已申请装备："},
            {"Spawned & entered ", "已生成并进入："}, {"Spawned ", "已生成："}}) {
        if (key.starts_with(prefix)) {
            const auto part = key.substr(std::string_view(prefix).size());
            if (builtin_zh_cn_table().contains(part)) return zh + localized(part);
        }
    }
    // Strip trailing "(N)" counter, translate stem, re-attach "(N)".
    const std::size_t lparen = key.rfind(" (");
    if (lparen != std::string_view::npos && lparen > 1u && key.back() == ')') {
        const std::string_view stem = key.substr(0u, lparen);
        const std::string_view suffix = key.substr(lparen);
        const auto& tbl = builtin_zh_cn_table();
        if (const auto it = tbl.find(stem); it != tbl.end()) {
            return std::string(it->second) + std::string(suffix);
        }
        static constexpr std::array<std::pair<std::string_view, std::string_view>, 32> kStemMap = {{
            {"Recently Spawned Vehicles", "最近生成的载具"},
            {"RECENTLY SPAWNED", "最近生成"},
            {"VEHICLE SPAWNER", "载具刷车器"},
            {"Favorite Vehicles", "收藏载具"},
            {"Manage Favorites", "管理收藏"},
            {"Manage Spawned Objects", "管理已生成物体"},
            {"Custom Vehicle Presets", "自定义载具预设"},
            {"SAVED BOOKMARKS", "自定义书签"},
            {"SAVED LOCATIONS", "已存地点"},
            {"LOADOUT PRESETS", "配置预设"},
            {"LUAU SCRIPTS", "Luau 脚本"},
            {"SPAWNED OBJECTS", "已生成物体"},
            {"NEARBY NPCS", "附近 NPC"},
            {"BODYGUARDS", "保镖"},
            {"LEONIDA LANDMARKS", "莱昂尼达地标"},
            {"SCENARIOS & EMOTES", "动作与场景表情"},
            {"ALL WORLD POIS", "全部世界地标"},
            {"ALL PEDS", "全部行人"},
            {"ALL WARDROBE ITEMS", "全部衣柜物品"},
            {"DELETE BOOKMARK", "删除书签"},
            {"DELETE LOADOUT", "删除配置"},
            {"EXAMPLE LUAU MODS", "示例 Luau 模组"},
            {"ALL PROPS", "全部物体"},
            {"WITH PICTURES", "含预览图"},
            {"With Pictures", "含预览图"},
            {"Prop Catalog", "物体目录"},
            {"Factory Versions", "原厂预设"},
            {"Unique Variants", "特殊变体"},
            {"Hidden & Unused", "隐藏与未启用"},
            {"INSTALLED ADD-ONS", "已安装载具扩展包"},
            {"ACTIVE STORY NODES", "活跃剧情节点"},
            {"SPAWN ANY NPC AS BODYGUARD", "将任意 NPC 生成为保镖"},
        }};
        for (const auto& [en_stem, zh_stem] : kStemMap) {
            if (stem == en_stem) {
                return std::string(zh_stem) + std::string(suffix);
            }
        }
    }

    // Dynamic "N menu" / "N menus" / "N item" / "N items" badges.
    if (ends_with(key, " menus")) {
        return std::string(key.substr(0u, key.size() - 6u)) + " 个菜单";
    }
    if (ends_with(key, " menu")) {
        return std::string(key.substr(0u, key.size() - 5u)) + " 个菜单";
    }
    if (ends_with(key, " items")) {
        return std::string(key.substr(0u, key.size() - 6u)) + " 项";
    }
    if (ends_with(key, " item")) {
        return std::string(key.substr(0u, key.size() - 5u)) + " 项";
    }

    // Dynamic prefix patterns.
    if (starts_with(key, "Language: ")) {
        return "界面语言: " + std::string(key.substr(10u));
    }
    if (starts_with(key, "Applied handling preset: ")) {
        const std::string_view name = key.substr(25u);
        const auto& tbl = builtin_zh_cn_table();
        const std::string preset_key = "Preset: " + std::string(name);
        if (const auto it = tbl.find(preset_key); it != tbl.end()) {
            return "已应用调校预设: " + std::string(it->second);
        }
        return "已应用调校预设: " + std::string(name);
    }
    if (starts_with(key, "Light Group: ")) {
        return "灯光分组: " + std::string(key.substr(13u));
    }
    if (starts_with(key, "Paint: ")) {
        return "车漆: " + std::string(key.substr(7u));
    }
    if (starts_with(key, "Set Plate: ")) {
        return "设置车牌: " + std::string(key.substr(11u));
    }
    if (starts_with(key, "Install ")) {
        return "安装 " + std::string(key.substr(8u));
    }
    if (starts_with(key, "Remove ")) {
        return "卸载 " + std::string(key.substr(7u));
    }
    if (starts_with(key, "Delete: ")) {
        return "删除: " + std::string(key.substr(8u));
    }
    if (starts_with(key, "Reload ")) {
        return "重载 " + std::string(key.substr(7u));
    }
    if (starts_with(key, "Spawn all ") && key.find("verified GTA VI 1.0.2.1 vehicles") != std::string_view::npos) {
        return "浏览并刷出全部已验证 GTA VI 1.0.2.1 载具分类。";
    }
    if (key == "Instant 1-click respawn for your last 10 spawned vehicles.") {
        return "一键重新刷出最近生成的 10 辆载具。";
    }
    if (key == "Configure auto-warp, pit-stop upgrades, unlock, cleanup, and spawn godmode.") {
        return "配置刷车后自动进车、满状态整备、自动解锁、清理旧车与刷车无敌。";
    }
    if (key == "Install or remove binary-verified 1.0.2.1 nitrous boost and vehicle tracker mod items.") {
        return "安装或卸载 1.0.2.1 已验证氮气加速与载具追踪器改装件。";
    }
    if (key == "Verified 1.0.2.1 sirens, fullbeam/all lights, dirt & interior sliders, engine health, nitrous, plate.") {
        return "警笛、远光/全部灯光、车身污渍、引擎耐久、氮气与自定义车牌。";
    }

    return {};
}

constexpr std::size_t kMinPrefixStem = 4u;
constexpr std::string_view kFullwidthColon = "：";
constexpr std::string_view kPrefixBoundaries = ": ('\"";

bool uses_fullwidth_colon(std::string_view code) noexcept {
    return code == "zh-CN" || code == "zh-TW" || code == "ja-JP";
}

bool space_split_is_safe(std::string_view rest) noexcept {
    if (rest.size() < 2u) {
        return false;
    }
    const char next = rest[1];
    return (next != ' ' && kPrefixBoundaries.find(next) != std::string_view::npos) ||
           std::isdigit(static_cast<unsigned char>(next)) != 0;
}

// Find the longest translated prefix of a label assembled with a runtime value.
template <typename LookupFn>
std::string translate_by_prefix(std::string_view key, bool fullwidth_colon, const LookupFn& lookup) {
    for (std::size_t cut = key.find_last_of(kPrefixBoundaries);
         cut != std::string_view::npos && cut >= kMinPrefixStem;
         cut = key.find_last_of(kPrefixBoundaries, cut - 1u)) {
        const auto stem_end = key.find_last_not_of(kPrefixBoundaries, cut - 1u);
        if (stem_end == std::string_view::npos || stem_end + 1u < kMinPrefixStem) {
            break;
        }
        const std::string_view rest = key.substr(cut);
        const char separator = rest.front();
        // Keep punctuation from entries such as "FILTER: " and "Owned: '".
        if (cut + 1u < key.size()) {
            if (const auto head = lookup(key.substr(0u, cut + 1u)); !head.empty()) {
                return std::string(head).append(rest.substr(1u));
            }
        }
        // A bare space in prose is insufficient evidence of an appended value.
        if (separator == ' ' && !space_split_is_safe(rest)) {
            continue;
        }
        const auto head = lookup(key.substr(0u, cut));
        if (head.empty()) {
            continue;
        }
        if (separator == ':' && fullwidth_colon) {
            const std::size_t value_start = rest.size() > 1u && rest[1] == ' ' ? 2u : 1u;
            return std::string(head).append(kFullwidthColon).append(rest.substr(value_start));
        }
        return std::string(head).append(rest);
    }
    return {};
}

} // namespace

bool decode_utf8_codepoint(std::string_view text,
                           std::size_t& pos,
                           std::uint32_t& out_cp) noexcept {
    if (pos >= text.size()) {
        return false;
    }
    const unsigned char b0 = static_cast<unsigned char>(text[pos]);
    if (b0 < 0x80u) {
        out_cp = b0;
        ++pos;
        return true;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (pos + 1u >= text.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1u]);
        if ((b1 & 0xC0u) != 0x80u) return false;
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x1Fu) << 6u) |
                                 static_cast<std::uint32_t>(b1 & 0x3Fu);
        if (cp < 0x80u) return false; // overlong
        out_cp = cp;
        pos += 2u;
        return true;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (pos + 2u >= text.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1u]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 2u]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x0Fu) << 12u) |
                                 (static_cast<std::uint32_t>(b1 & 0x3Fu) << 6u) |
                                 static_cast<std::uint32_t>(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
        out_cp = cp;
        pos += 3u;
        return true;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (pos + 3u >= text.size()) return false;
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1u]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 2u]);
        const unsigned char b3 = static_cast<unsigned char>(text[pos + 3u]);
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x07u) << 18u) |
                                 (static_cast<std::uint32_t>(b1 & 0x3Fu) << 12u) |
                                 (static_cast<std::uint32_t>(b2 & 0x3Fu) << 6u) |
                                 static_cast<std::uint32_t>(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return false;
        out_cp = cp;
        pos += 4u;
        return true;
    }
    return false;
}

bool is_valid_utf8(std::string_view text) noexcept {
    std::size_t pos = 0u;
    std::uint32_t cp = 0u;
    while (pos < text.size()) {
        if (!decode_utf8_codepoint(text, pos, cp)) {
            return false;
        }
    }
    return true;
}

bool string_contains_non_ascii(std::string_view text) noexcept {
    for (unsigned char c : text) {
        if (c >= 0x80u) {
            return true;
        }
    }
    return false;
}

bool is_cjk_codepoint(std::uint32_t cp) noexcept {
    return (cp >= 0x2E80u && cp <= 0x9FFFu) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE30u && cp <= 0xFE4Fu) ||
           (cp >= 0xFF00u && cp <= 0xFFEFu) ||
           (cp >= 0xAC00u && cp <= 0xD7AFu) ||
           (cp >= 0x20000u && cp <= 0x2FA1Fu);
}

bool string_contains_cjk(std::string_view text) noexcept {
    std::size_t pos = 0u;
    std::uint32_t cp = 0u;
    while (pos < text.size()) {
        if (!decode_utf8_codepoint(text, pos, cp)) {
            ++pos;
            continue;
        }
        if (is_cjk_codepoint(cp)) {
            return true;
        }
    }
    return false;
}

void append_utf8_codepoint(std::string& out, std::uint32_t cp) {
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::filesystem::path resolve_default_locales_dir() {
#ifdef _WIN32
    const auto mod_dir = query_self_module_dir();
    if (!mod_dir.empty()) {
        return mod_dir / L"locales";
    }
#endif
    std::error_code ec;
    return std::filesystem::current_path(ec) / "locales";
}

bool parse_locale_json(std::string_view raw,
                       std::unordered_map<std::string, std::string>& out_strings,
                       std::string& out_display_name) {
    out_strings.clear();
    out_display_name.clear();

    // Strip optional UTF-8 BOM.
    if (raw.size() >= 3u &&
        static_cast<unsigned char>(raw[0]) == 0xEFu &&
        static_cast<unsigned char>(raw[1]) == 0xBBu &&
        static_cast<unsigned char>(raw[2]) == 0xBFu) {
        raw.remove_prefix(3u);
    }

    std::size_t pos = 0u;
    skip_ws(raw, pos);
    if (pos >= raw.size() || raw[pos] != '{') {
        return false;
    }
    ++pos;

    std::unordered_map<std::string, std::string> parsed;
    std::string display_name;
    bool first = true;

    for (;;) {
        skip_ws(raw, pos);
        if (pos >= raw.size()) {
            return false;
        }
        if (raw[pos] == '}') {
            ++pos;
            break;
        }
        if (!first) {
            if (raw[pos] != ',') {
                return false;
            }
            ++pos;
            skip_ws(raw, pos);
            if (pos < raw.size() && raw[pos] == '}') {
                // Allow trailing comma gracefully.
                ++pos;
                break;
            }
        }
        first = false;

        std::string key;
        if (!parse_json_utf8_string(raw, pos, key)) {
            return false;
        }
        skip_ws(raw, pos);
        if (pos >= raw.size() || raw[pos] != ':') {
            return false;
        }
        ++pos;
        skip_ws(raw, pos);
        if (pos >= raw.size()) {
            return false;
        }

        if (key == "_meta" && raw[pos] == '{') {
            // Optional metadata block: { "name": "Français" }
            ++pos;
            bool meta_first = true;
            for (;;) {
                skip_ws(raw, pos);
                if (pos >= raw.size()) return false;
                if (raw[pos] == '}') { ++pos; break; }
                if (!meta_first) {
                    if (raw[pos] != ',') return false;
                    ++pos;
                    skip_ws(raw, pos);
                }
                meta_first = false;
                std::string mk;
                if (!parse_json_utf8_string(raw, pos, mk)) return false;
                skip_ws(raw, pos);
                if (pos >= raw.size() || raw[pos] != ':') return false;
                ++pos;
                skip_ws(raw, pos);
                if (pos < raw.size() && raw[pos] == '"') {
                    std::string mv;
                    if (!parse_json_utf8_string(raw, pos, mv)) return false;
                    if (mk == "name" && !mv.empty()) {
                        display_name = std::move(mv);
                    }
                } else {
                    if (!skip_json_value(raw, pos)) return false;
                }
            }
            continue;
        }

        if (raw[pos] == '"') {
            std::string val;
            if (!parse_json_utf8_string(raw, pos, val)) {
                return false;
            }
            if (key == "_name") {
                if (!val.empty()) {
                    display_name = std::move(val);
                }
            } else if (!key.empty() && !val.empty() && parsed.size() < kMaxLocaleEntries) {
                parsed[std::move(key)] = std::move(val);
            }
        } else {
            if (!skip_json_value(raw, pos)) {
                return false;
            }
        }
    }

    skip_ws(raw, pos);
    if (pos != raw.size()) {
        return false;
    }

    out_strings = std::move(parsed);
    out_display_name = std::move(display_name);
    return true;
}

MenuI18n::MenuI18n() : locales_dir_(resolve_default_locales_dir()) {
    refresh_locales();
}

MenuI18n::MenuI18n(std::filesystem::path locales_dir)
    : locales_dir_(std::move(locales_dir)) {
    refresh_locales();
}

void MenuI18n::set_locales_dir(std::filesystem::path locales_dir) {
    std::lock_guard<std::mutex> lk(mutex_);
    locales_dir_ = std::move(locales_dir);
    refresh_locales_locked();
}

std::filesystem::path MenuI18n::locales_dir() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return locales_dir_;
}

void MenuI18n::refresh_locales() {
    std::lock_guard<std::mutex> lk(mutex_);
    refresh_locales_locked();
}

void MenuI18n::refresh_locales_locked() {
    overrides_.clear();
    if (ensure_locales_dir(locales_dir_)) {
        std::error_code ec;
        for (auto entry = std::filesystem::directory_iterator(locales_dir_, ec);
             !ec && entry != std::filesystem::directory_iterator();
             entry.increment(ec)) {
            const auto& p = entry->path();
            std::string ext = p.extension().string();
            for (char& c : ext) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (ext != ".json" || !is_safe_locale_file(p)) {
                continue;
            }
            const std::string raw_stem = p.stem().string();
            const std::string code = sanitize_language_code(raw_stem);
            if (code.empty()) {
                continue;
            }
            std::ifstream ifs(p, std::ios::binary);
            if (!ifs) {
                continue;
            }
            std::ostringstream ss;
            ss << ifs.rdbuf();
            std::unordered_map<std::string, std::string> strings;
            std::string display_name;
            if (!parse_locale_json(ss.str(), strings, display_name)) {
                continue;
            }
            if (display_name.empty()) {
                display_name = default_display_name_for_code(code);
            }
            overrides_[code] = LoadedOverride{code, std::move(display_name), std::move(strings)};
        }
    }

    // If active language was an external file that disappeared, fall back to "en".
    if (active_language_ != "en" && active_language_ != "zh-CN" &&
        overrides_.find(active_language_) == overrides_.end()) {
        active_language_ = "en";
    }
    ++revision_;
}

bool MenuI18n::set_language(std::string_view code) {
    const std::string clean = sanitize_language_code(code);
    std::lock_guard<std::mutex> lk(mutex_);
    const bool known = (clean == "en") || (clean == "zh-CN") ||
                       (overrides_.find(clean) != overrides_.end());
    const std::string next = known ? clean : std::string("en");
    if (active_language_ != next) {
        active_language_ = next;
        ++revision_;
    }
    return known;
}

std::string MenuI18n::language() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return active_language_;
}

std::string MenuI18n::language_display_name(std::string_view code) const {
    const std::string clean = sanitize_language_code(code);
    std::lock_guard<std::mutex> lk(mutex_);
    if (const auto it = overrides_.find(clean); it != overrides_.end() && !it->second.display_name.empty()) {
        return it->second.display_name;
    }
    return default_display_name_for_code(clean);
}

std::vector<LocaleDescriptor> MenuI18n::available_locales() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<LocaleDescriptor> out;
    out.push_back(LocaleDescriptor{
        "en",
        overrides_.count("en") ? overrides_.at("en").display_name : std::string("English"),
        true,
        overrides_.count("en") > 0u,
    });
    out.push_back(LocaleDescriptor{
        "zh-CN",
        overrides_.count("zh-CN") ? overrides_.at("zh-CN").display_name : std::string("简体中文"),
        true,
        overrides_.count("zh-CN") > 0u,
    });

    std::vector<std::string> extra_codes;
    for (const auto& [code, ov] : overrides_) {
        if (code != "en" && code != "zh-CN") {
            extra_codes.push_back(code);
        }
    }
    std::sort(extra_codes.begin(), extra_codes.end());
    for (const auto& code : extra_codes) {
        const auto& ov = overrides_.at(code);
        out.push_back(LocaleDescriptor{code, ov.display_name, false, true});
    }
    return out;
}

bool MenuI18n::active_language_needs_cjk() const {
    std::lock_guard<std::mutex> lk(mutex_);
    if (active_language_ == "zh-CN" || active_language_ == "zh-TW" ||
        active_language_ == "ja" || active_language_ == "ko") {
        return true;
    }
    if (const auto it = overrides_.find(active_language_); it != overrides_.end()) {
        if (string_contains_non_ascii(it->second.display_name)) {
            return true;
        }
        for (const auto& [k, v] : it->second.strings) {
            (void)k;
            if (string_contains_non_ascii(v)) {
                return true;
            }
        }
    }
    return false;
}

std::string MenuI18n::translate_locked(const std::string& code, std::string_view key) const {
    if (key.empty()) {
        return {};
    }
    const bool fullwidth_colon = uses_fullwidth_colon(code);
    if (const auto ov_it = overrides_.find(code); ov_it != overrides_.end()) {
        const auto& strings = ov_it->second.strings;
        const auto lookup_override = [&strings](std::string_view text) -> std::string_view {
            const auto it = strings.find(std::string(text));
            return it == strings.end() ? std::string_view{} : std::string_view(it->second);
        };
        if (const auto exact = lookup_override(key); !exact.empty()) {
            return std::string(exact);
        }
        if (code == "zh-CN") {
            using V = std::string_view;
            // Language data lives outside the binary. Keep bare words scoped to clothing.
            const auto clothing = [&](V text) {
                const auto pos = text.ends_with(")") ? text.rfind(" (") : V::npos;
                const auto stem = text.substr(0, pos);
                const auto variant = pos == V::npos ? V{} : text.substr(pos + 2, text.size() - pos - 3);
                const auto name = lookup_override("cnw." + std::string(stem));
                const auto colour = lookup_override("cnw." + std::string(variant));
                if (name.empty() && colour.empty()) return std::string{};
                auto result = name.empty() ? translate_zh_cn_dynamic("wardrobe.label." + std::string(stem)) : std::string(name);
                if (!variant.empty()) {
                    result += "（" + (colour.empty() ? translate_zh_cn_dynamic("wardrobe.label." + std::string(variant)) : std::string(colour)) + "）";
                }
                return result;
            };
            if (key.starts_with("wardrobe.label.")) {
                if (auto label = clothing(key.substr(15)); !label.empty()) return label;
            }
            const auto hash = [](V digits) {
                uint64_t value = 0;
                auto end = digits.data() + digits.size();
                const auto parsed = std::from_chars(digits.data(), end, value, 16);
                return parsed.ec == std::errc{} && parsed.ptr == end ? value : uint64_t{};
            };
            if (key.starts_with("Ped 0x") || key.starts_with("NPC 0x")) {
                if (const auto* ped = ped_catalog::find_ped_catalog_entry(hash(key.substr(6)))) {
                    const auto display = lookup_override(ped->name);
                    if (!display.empty()) return std::string(display) + " [" + std::string(key.substr(4)) + "]";
                }
                return "未知角色 " + std::string(key.substr(4));
            }
            if (key.starts_with("Item 0x") && key.size() == 15) {
                const auto* item = wardrobe_catalog::find_wardrobe_item(static_cast<uint32_t>(hash(key.substr(7))));
                if (item && item->name_idx != 0) {
                    const auto original = wardrobe_catalog::format_wardrobe_item_label(*item);
                    auto name = clothing(original);
                    if (name.empty()) name = translate_zh_cn_dynamic("wardrobe.label." + original);
                    return name + " · " + std::string(key.substr(5));
                }
                return "未知物品 " + std::string(key.substr(5));
            }
            if (key.starts_with("Kit 0x")) {
                auto label = "服饰套件 " + std::string(key.substr(4));
                if (label.ends_with(" pcs)")) label.replace(label.size()-5,5," 件)");
                return label;
            }
            if (key.starts_with("Preset 0x")) return "穿搭预设 " + std::string(key.substr(7));
            if (key.starts_with("Prop 0x")) return "未知物体 " + std::string(key.substr(5));
            if (key.starts_with("World Prop [")) return "场景物体 " + std::string(key.substr(11));
            if (key.starts_with("Loaded Prop [")) return "已加载物体 " + std::string(key.substr(12));
        }
        if (auto prefixed = translate_by_prefix(key, fullwidth_colon, lookup_override); !prefixed.empty()) {
            return prefixed;
        }
    }
    if (code == "zh-CN") {
        const auto& tbl = builtin_zh_cn_table();
        const auto lookup_builtin = [&tbl](std::string_view text) -> std::string_view {
            const auto it = tbl.find(text);
            return it == tbl.end() ? std::string_view{} : it->second;
        };
        if (const auto exact = lookup_builtin(key); !exact.empty()) {
            return std::string(exact);
        }
        if (auto dynamic = translate_zh_cn_dynamic(key); !dynamic.empty()) {
            return dynamic;
        }
        if (auto prefixed = translate_by_prefix(key, fullwidth_colon, lookup_builtin); !prefixed.empty()) {
            return prefixed;
        }
    }
    return std::string(key);
}

std::string MenuI18n::translate(std::string_view key) const {
    std::lock_guard<std::mutex> lk(mutex_);
    auto text = translate_locked(active_language_, key);
    // Expand embedded IDs in help text and notifications, once. Do not rewrite input.
    if (active_language_ == "zh-CN" && text.find('_') != std::string::npos &&
        text.find(" · ") == std::string::npos) {
        if (auto it = overrides_.find(active_language_); it != overrides_.end()) {
            constexpr std::string_view chars = "abcdefghijklmnopqrstuvwxyz0123456789_";
            for (size_t i = text.find('_'); i != std::string::npos; i = text.find('_', i)) {
                const size_t start = text.find_last_not_of(chars, i) + 1;
                const auto end = text.find_first_not_of(chars, i);
                const auto id = text.substr(start, end - start);
                const auto match = it->second.strings.find(id);
                if (match != it->second.strings.end() && match->second.ends_with(" · " + id)) {
                    text.replace(start, id.size(), match->second);
                    i = start + match->second.size();
                } else if (end == std::string::npos) break;
                else i = end;
            }
        }
    }
    return text;
}

std::string MenuI18n::translate_in(std::string_view code, std::string_view key) const {
    const std::string clean = sanitize_language_code(code);
    std::lock_guard<std::mutex> lk(mutex_);
    return translate_locked(clean, key);
}

std::string MenuI18n::collect_active_utf8_corpus() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::string corpus;
    corpus.reserve(8192u);
    // Always include built-in & community language names so Settings > Language renders
    // CJK, Latin-Extended, and Cyrillic names crisply even while the UI is set to English.
    corpus += "English 简体中文 Español Português (BR) Deutsch Français Русский ";
    if (uses_fullwidth_colon(active_language_)) {
        corpus += kFullwidthColon;
    }
    for (const auto& [code, ov] : overrides_) {
        (void)code;
        corpus += ov.display_name;
        corpus.push_back(' ');
    }
    if (active_language_ == "zh-CN") {
        for (const auto& [k, v] : builtin_zh_cn_table()) {
            (void)k;
            corpus += v;
        }
        corpus += "获取若已拥有则直接装备“”按原厂预设生成基础车型左右键或手柄可切换收藏取消并进入申请：。";
        corpus += "套装已就绪件武器个预设默认保存处理获取并装备长枪携带上限爆炸效果触发伤害倍数一击必杀已开启（）：";
        corpus += "、。上下不个中为主件会传伴位作你使保值全共其切删到制前加动募卸原及变可右同名后向吻命和品哈回型复外娅家将已希带干并应快恢情或戴扫招拥择按换捷描搜搭撤操擦方有杰查森模次此浏清物狗猫玩生用留的看短离种称穿等筛类精索自至色蛙血被西观览角解认设证该详距身车载迹送选部野销锁键镖除露青面预验鱼鲨鳄鸟默";
        corpus += "、。《》个中义人仅件传位作例保值停公切列创到刷前加动原可右后向启和哈回地场夹定小已希并度建开弧当态成或扫找捕换据探描撞播收放数文新方无时星景未本标段测点状生用的知碰示脚自至英藏行表证识请起车载运近追送里重键镖阶附面项验";
        corpus += "、。一万上下不与个中为主久义书人从他令件任传伴但位体余作使例保修倍值偏停允元充免入全公关其具典兼再写冷减出切列删到制前剧加务动包单即却卸参发取可台右号同后向启命和品哈回在地场型境墙增备复天失头字存安定容导将小少已布希常并应度开式弹当录往待得快情成或戴户所扣执找拆拒择换捷接搭播收改放效数文新方无时是景暂更替有期未本束来果柜查标栏案档模次款正此段气永求治法消源滤漆点热片版牌物率环现生用由电画疗的盘目看确磁示种秒称程穿立符第等签米类系线结绝缺置美能脚自至航色药获菜藏行衣补表被装规角解认记许设识该请读豁败账贴资超身车转载输近进送选逗速部配里重金钱银链锁键镖镜长闭间阶附限除面页项预额飞高";
        corpus += "标记重载执法豁免秒更新脚本时间戳容量满拒绝接收槽位可能已先启进行热附着放地面移至身边参数";
        corpus += "未知角色物品服饰套件穿搭预设场景已加载";
        // Dynamic pattern glyphs used in translate_zh_cn_dynamic
        corpus += "最近生成的载具刷车器收藏管理已生成物体自定义预设书签已存地点配置脚本附近保镖莱昂尼达地标动作场景表情全部世界行人衣柜物品删除示例模组个菜单项界面语言已应用调校灯光分组车漆设置车牌安装卸载重载浏览并出分类一键重新辆满状态整备自动进清理旧无敌氮气加速追踪器改装件警笛远光污渍引擎耐久";
        corpus += "原厂预览图显示基础车型选择回车将“”第章主线角色任务联系人剧情流程节点活跃目录未命名我的车库搜索动物命名暂停力量体能专注均设为级训练等级实时生命值整数不可用该选项当前不在页面上绑定保留恢复冲突键也是热生效条件始终仅步行副方块移除进入检查注册状态原生表中刷新流式动作包动画未能播放存入转账特殊变体隐藏含扩展方案跳过排队重命名";
        corpus += "×米左右中大小号宽窄版匝道国道州际公路（）";
    }
    if (const auto ov_it = overrides_.find(active_language_); ov_it != overrides_.end()) {
        for (const auto& [k, v] : ov_it->second.strings) {
            (void)k;
            corpus += v;
        }
    }
    return corpus;
}

std::uint64_t MenuI18n::revision() const noexcept {
    std::lock_guard<std::mutex> lk(mutex_);
    return revision_;
}

MenuI18n& global_menu_i18n() {
    static MenuI18n instance;
    return instance;
}

} // namespace vise_menu
