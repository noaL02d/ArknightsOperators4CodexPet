#pragma once

#include <cstdlib>
#include <array>
#include <map>
#include <utility>
#include <string>
#include <vector>

enum class Form { Base, Battle };
enum class BaseState { Stand, Sit, Lie };
enum class BattleState { Default, Skill1, Skill2, Skill3 };
enum class DragMode { None, Move };

struct Step {
  Form model = Form::Base;
  std::string anim;
  bool loop = false;
};

struct PetPlan {
  std::vector<Step> steps;
  DragMode dragMode = DragMode::None;
  bool busy = false;
  std::string idleKey;  // Retain the selected pose even when the loop is a movement clip.
};

// Keys are semantic names, never Spine clip names.
struct Behavior {
  std::vector<std::string> enterForm, exitForm, enter, exit, click, lift, land;
  std::string move;
  bool draggable = true;
};

struct Capabilities {
  std::array<std::string, 7> idle{};
  std::array<Behavior, 7> actions{};
  bool has(int index) const { return index >= 0 && index < 7 && !idle[index].empty(); }
  int first(Form f) const {
    for (int i = f == Form::Base ? 0 : 3; i < (f == Form::Base ? 3 : 7); ++i)
      if (has(i)) return i;
    return -1;
  }
};

class PetStateMachine {
 public:
  Form form = Form::Base;
  BaseState baseState = BaseState::Stand;
  BattleState battleState = BattleState::Default;
  bool busy = false;
  DragMode dragMode = DragMode::None;
  Capabilities caps;

  int index(Form f) const { return f == Form::Base ? int(baseState) : 3 + int(battleState); }

  void reset(Form f, BaseState base, BattleState battle) {
    form = f;
    baseState = base;
    battleState = battle;
    if (!caps.has(index(Form::Base)) && caps.first(Form::Base) >= 0)
      baseState = BaseState(caps.first(Form::Base));
    if (!caps.has(index(Form::Battle)) && caps.first(Form::Battle) >= 0)
      battleState = BattleState(caps.first(Form::Battle) - 3);
    if (!caps.has(index(form))) form = form == Form::Base ? Form::Battle : Form::Base;
    markIdle();
  }
  void markIdle() {
    busy = false;
    dragMode = DragMode::None;
  }
  PetPlan idlePlan() { return finish({}); }
  PetPlan setForm(Form f) { return select(index(f)); }
  PetPlan toggleForm() { return setForm(form == Form::Base ? Form::Battle : Form::Base); }
  PetPlan setBaseState(BaseState s) { return select(int(s)); }
  PetPlan setBattleState(BattleState s) { return select(3 + int(s)); }
  PetPlan cycleState() {
    const int first = form == Form::Base ? 0 : 3, count = first ? 4 : 3;
    for (int n = 1; n < count; ++n) {
      int candidate = first + (index(form) - first + n) % count;
      if (caps.has(candidate)) return select(candidate);
    }
    return idlePlan();
  }
  PetPlan select(int i) {
    if (!caps.has(i) || i == index(form)) return idlePlan();
    const Form next = i < 3 ? Form::Base : Form::Battle;
    const bool sameForm = form == next;
    const auto& from = caps.actions[index(form)];
    const auto& to = caps.actions[i];
    std::vector<Step> steps;
    append(steps, next == form ? from.exit : from.exitForm);
    form = next;
    if (i < 3)
      baseState = BaseState(i);
    else
      battleState = BattleState(i - 3);
    append(steps, sameForm ? to.enter : to.enterForm);
    return finish(std::move(steps));
  }
  PetPlan click() {
    const auto& choices = caps.actions[index(form)].click;
    if (busy || choices.empty()) return idlePlan();
    return finish({Step{form, choices[std::rand() % choices.size()], false}});
  }
  PetPlan dragStart() {
    const auto& a = caps.actions[index(form)];
    if (!a.draggable) return idlePlan();
    std::vector<Step> steps;
    if (!a.move.empty()) append(steps, a.lift);
    return finish(std::move(steps), true, a.move);
  }
  PetPlan dragEnd() {
    std::vector<Step> steps;
    const auto& a = caps.actions[index(form)];
    if (a.draggable && !a.move.empty()) append(steps, a.land);
    return finish(std::move(steps));
  }

 private:
  void append(std::vector<Step>& steps, const std::vector<std::string>& keys) const {
    for (const auto& key : keys) steps.push_back({form, key, false});
  }
  PetPlan finish(std::vector<Step> steps, bool drag = false, const std::string& move = {}) {
    busy = !drag && !steps.empty();
    dragMode = drag ? DragMode::Move : DragMode::None;
    steps.push_back({form, move.empty() ? caps.idle[index(form)] : move, true});
    return {std::move(steps), dragMode, busy, caps.idle[index(form)]};
  }
};
