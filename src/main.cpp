#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

using namespace geode::prelude;

// ---------------------------------------------------------------- state

struct MacroPress {
	int frame;
	bool p2;
};

static int s_lastClick = -1;                 // frame of your last click (-1 = none)
static int s_prevClick = -1;                 // frame of the click before it
static std::optional<int> s_lastDiff;        // your last click minus nearest macro press
static std::vector<MacroPress> s_presses;    // macro presses, sorted by frame

// ---------------------------------------------------------------- macro

// Difference (your click - macro click) to the nearest macro press of the same player.
static std::optional<int> nearestDiff(int frame, bool p2) {
	std::optional<int> best;
	for (auto const& press : s_presses) {
		if (press.p2 != p2) continue;
		int d = frame - press.frame;
		if (!best || std::abs(d) < std::abs(*best)) best = d;
		if (press.frame > frame + 60) break; // sorted, nothing closer further on
	}
	if (best && std::abs(*best) > 60) return std::nullopt;
	return best;
}

// Loads a GDR-style JSON macro:
//   { "inputs": [ { "frame": 30, "btn": 1, "2p": false, "down": true }, ... ] }
// A bare array of such inputs also works. Only presses of button 1 are kept.
static void loadMacro(GJGameLevel* level) {
	s_presses.clear();
	auto mod = Mod::get();

	auto path = mod->getSettingValue<std::filesystem::path>("macro-path");
	if (path.empty()) {
		path = mod->getSaveDir() / "macros" / fmt::format("{}.json", level->m_levelID.value());
		std::error_code ec;
		if (!std::filesystem::exists(path, ec)) return; // no macro for this level, stay quiet
	}

	auto text = utils::file::readString(path);
	if (text.isErr()) {
		Notification::create("Macro: can't read file", NotificationIcon::Error)->show();
		return;
	}

	auto parsed = matjson::Value::parse(text.unwrap());
	if (parsed.isErr()) {
		Notification::create("Macro: invalid JSON", NotificationIcon::Error)->show();
		return;
	}
	auto root = parsed.unwrap();

	matjson::Value* list = nullptr;
	if (root.isArray()) {
		list = &root;
	}
	else if (root.isObject() && root.contains("inputs")) {
		list = &root["inputs"];
	}
	if (!list || !list->isArray()) {
		Notification::create("Macro: no \"inputs\" array", NotificationIcon::Error)->show();
		return;
	}

	auto arr = list->asArray();
	if (arr.isErr()) {
		Notification::create("Macro: no \"inputs\" array", NotificationIcon::Error)->show();
		return;
	}

	int offset = static_cast<int>(mod->getSettingValue<int64_t>("frame-offset"));

	for (auto& in : arr.unwrap()) {
		if (!in.isObject()) continue;

		auto frame = in["frame"].asInt();
		if (frame.isErr()) continue;

		bool down = in.contains("down") ? in["down"].asBool().unwrapOr(false) : true;
		if (!down) continue;

		int btn = 1;
		if (in.contains("btn")) btn = static_cast<int>(in["btn"].asInt().unwrapOr(1));
		else if (in.contains("button")) btn = static_cast<int>(in["button"].asInt().unwrapOr(1));
		if (btn != 1) continue;

		bool p2 = false;
		if (in.contains("2p")) p2 = in["2p"].asBool().unwrapOr(false);
		else if (in.contains("player2")) p2 = in["player2"].asBool().unwrapOr(false);

		s_presses.push_back({static_cast<int>(frame.unwrap()) + offset, p2});
	}

	std::stable_sort(s_presses.begin(), s_presses.end(), [](MacroPress const& a, MacroPress const& b) {
		return a.frame < b.frame;
	});

	Notification::create(
		fmt::format("Macro loaded: {} clicks", s_presses.size()),
		s_presses.empty() ? NotificationIcon::Warning : NotificationIcon::Success
	)->show();
}

static void setIfChanged(CCLabelBMFont* label, std::string& cache, std::string const& text) {
	if (cache == text) return;
	cache = text;
	label->setString(text.c_str());
}

// ---------------------------------------------------------------- hooks

// Records the frame of every press while playing a level
class $modify(FCBaseGameLayer, GJBaseGameLayer) {
	void handleButton(bool down, int button, bool isPlayer1) {
		if (down && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
			int frame = m_gameState.m_currentProgress;
			s_prevClick = s_lastClick;
			s_lastClick = frame;
			if (button == 1) s_lastDiff = nearestDiff(frame, !isPlayer1);
		}
		GJBaseGameLayer::handleButton(down, button, isPlayer1);
	}
};

class $modify(FCPlayLayer, PlayLayer) {
	struct Fields {
		CCLabelBMFont* frameLabel = nullptr;
		CCLabelBMFont* clickLabel = nullptr;
		CCLabelBMFont* macroLabel = nullptr;
		std::string frameText;
		std::string clickText;
		std::string macroText;
	};

	bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
		if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;

		auto mod = Mod::get();

		s_lastClick = -1;
		s_prevClick = -1;
		s_lastDiff.reset();
		s_presses.clear();
		if (mod->getSettingValue<bool>("load-macro")) loadMacro(level);

		if (!mod->getSettingValue<bool>("show-counter")) return true;

		auto win = CCDirector::get()->getWinSize();
		auto corner = mod->getSettingValue<std::string>("corner");
		bool top = corner.starts_with("Top");
		bool right = corner.ends_with("right");
		float pad = 6.f;
		float scale = static_cast<float>(mod->getSettingValue<double>("scale"));
		auto opacity = static_cast<GLubyte>(mod->getSettingValue<int64_t>("opacity"));
		float lineH = 38.f * scale; // approx. height of one bigFont line

		std::vector<CCLabelBMFont*> rows;
		auto add = [&](char const* text) {
			auto label = CCLabelBMFont::create(text, "bigFont.fnt");
			label->setScale(scale);
			label->setOpacity(opacity);
			label->setAnchorPoint({right ? 1.f : 0.f, top ? 1.f : 0.f});
			m_uiLayer->addChild(label, 100);
			rows.push_back(label);
			return label;
		};

		auto f = m_fields.self();
		f->frameLabel = add("Frame: 0");
		if (mod->getSettingValue<bool>("show-clicks")) f->clickLabel = add("Click: -");
		if (!s_presses.empty()) f->macroLabel = add("Macro: -");

		float x = right ? win.width - pad : pad;
		for (size_t i = 0; i < rows.size(); i++) {
			float y = top
				? win.height - pad - static_cast<float>(i) * lineH
				: pad + static_cast<float>(rows.size() - 1 - i) * lineH;
			rows[i]->setPosition({x, y});
		}
		return true;
	}

	void resetLevel() {
		s_lastClick = -1;
		s_prevClick = -1;
		s_lastDiff.reset();
		PlayLayer::resetLevel();
	}

	void postUpdate(float dt) {
		PlayLayer::postUpdate(dt);

		auto f = m_fields.self();
		if (!f->frameLabel) return;

		int frame = m_gameState.m_currentProgress;
		setIfChanged(f->frameLabel, f->frameText, fmt::format("Frame: {}", frame));

		if (f->clickLabel) {
			std::string text = s_lastClick < 0 ? "Click: -" : fmt::format("Click: {}", s_lastClick);
			if (s_lastClick >= 0 && s_prevClick >= 0) {
				text += fmt::format(" (+{})", s_lastClick - s_prevClick);
			}
			if (s_lastDiff) text += fmt::format(" | d {:+}", *s_lastDiff);
			setIfChanged(f->clickLabel, f->clickText, text);
		}

		if (f->macroLabel) {
			auto it = std::lower_bound(
				s_presses.begin(), s_presses.end(), frame,
				[](MacroPress const& p, int fr) { return p.frame < fr; }
			);
			std::string text = it == s_presses.end()
				? "Macro: done"
				: fmt::format("Macro: next {} (in {})", it->frame, it->frame - frame);
			setIfChanged(f->macroLabel, f->macroText, text);
		}
	}
};
