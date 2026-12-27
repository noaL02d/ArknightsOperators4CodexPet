#include "spine_player.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

#include "image.h"
#include "json.h"
#include "log.h"

namespace {

class DirectTextureLoader : public spine::TextureLoader {
 public:
  explicit DirectTextureLoader(Renderer& renderer) : renderer_(renderer) {}

  void load(spine::AtlasPage& page, const spine::String& path) override {
    std::vector<unsigned char> rgba;
    int width = 0;
    int height = 0;
    if (!loadImageRGBA(widen(path.buffer()), rgba, width, height)) {
      PETLOG("pet: failed to load texture %s\n", path.buffer());
      return;
    }
    Texture2D* texture = renderer_.createTexture(rgba.data(), width, height);
    PETLOG("pet: texture %s %dx%d -> %p\n", path.buffer(), width, height,
           static_cast<void*>(texture));
    if (texture) page.setRendererObject(texture);
  }

  void unload(void* texture) override { renderer_.dropTexture(static_cast<Texture2D*>(texture)); }

 private:
  Renderer& renderer_;
};

struct Bounds {
  float minX = FLT_MAX;
  float minY = FLT_MAX;
  float maxX = -FLT_MAX;
  float maxY = -FLT_MAX;
  bool valid() const { return maxX >= minX && maxY >= minY; }
  void include(const Bounds& b) {
    minX = std::min(minX, b.minX);
    minY = std::min(minY, b.minY);
    maxX = std::max(maxX, b.maxX);
    maxY = std::max(maxY, b.maxY);
  }
};

Bounds measure(spine::Skeleton& skeleton, const std::vector<int>& indices, std::vector<float>& v) {
  Bounds bounds;
  auto& slots = skeleton.getSlots();
  for (auto i : indices) {
    auto* slot = slots[i];
    auto* attachment = slot->getAttachment();
    if (!attachment || !slot->getBone().isActive() || slot->getColor().a <= 0) continue;
    if (attachment->getRTTI().instanceOf(spine::RegionAttachment::rtti)) {
      v.resize(8);
      static_cast<spine::RegionAttachment*>(attachment)
          ->computeWorldVertices(slot->getBone(), v.data(), 0, 2);
    } else if (attachment->getRTTI().instanceOf(spine::MeshAttachment::rtti)) {
      auto* mesh = static_cast<spine::MeshAttachment*>(attachment);
      v.resize(mesh->getWorldVerticesLength());
      if (!v.empty()) mesh->computeWorldVertices(*slot, 0, v.size(), v.data(), 0, 2);
    } else
      continue;
    for (size_t k = 0; k + 1 < v.size(); k += 2) {
      bounds.minX = std::min(bounds.minX, v[k]);
      bounds.minY = std::min(bounds.minY, v[k + 1]);
      bounds.maxX = std::max(bounds.maxX, v[k]);
      bounds.maxY = std::max(bounds.maxY, v[k + 1]);
    }
  }
  return bounds;
}

// Verify the two length-prefixed header strings before handing data to the 3.8 reader.
bool compatible(const std::vector<unsigned char>& bytes) {
  size_t at = 0;
  for (int i = 0; i < 2; ++i) {
    size_t n = 0;
    for (int shift = 0;; shift += 7) {
      if (shift > 28 || at >= bytes.size()) return false;
      unsigned char b = bytes[at++];
      n |= size_t(b & 127) << shift;
      if (!(b & 128)) break;
    }
    if (n) --n;
    if (n > bytes.size() - at) return false;
    if (i && (n < 5 || memcmp(bytes.data() + at, "3.8.", 4))) return false;
    at += n;
  }
  return at + 32 < bytes.size();
}

// All poses use the same world canvas, with (0,0) at ground level.
// Reserve space below the alignment line for dangling legs in seated poses.
constexpr float kHipHeight = .36f;

void limitRoot(spine::Bone* root, float limit) {
  if (!root) return;
  const float x = root->getData().getX(), y = root->getData().getY();
  root->setX(std::clamp(root->getX(), x - limit, x + limit));
  root->setY(std::clamp(root->getY(), y - limit, y + limit));
}

spine::BlendMode blendForSlot(spine::Slot* slot) { return slot->getData().getBlendMode(); }

}  // namespace

SpinePlayer::~SpinePlayer() { shutdown(); }

void SpinePlayer::shutdown() {
  activeEntry_ = nullptr;
  stepComplete_ = false;
  currentAnimation_.clear();
  plan_ = {};
  transitionOffset_ = {};
  if (state_) {
    delete state_;
    state_ = nullptr;
  }
  if (stateData_) {
    delete stateData_;
    stateData_ = nullptr;
  }
  if (skeleton_) {
    delete skeleton_;
    skeleton_ = nullptr;
  }
  for (Model& model : models_) {
    if (model.data) {
      delete model.data;
      model.data = nullptr;
    }
    if (model.atlas) {
      delete model.atlas;
      model.atlas = nullptr;
    }
    model.texture = nullptr;
  }
  ready_ = false;
}

bool SpinePlayer::loadModel(Renderer& renderer, OperatorManifest& manifest, int formIndex,
                            Model& out) {
  std::string atlasText;
  if (!readFileText(manifest.atlasPath[formIndex], atlasText)) {
    PETLOG("pet: cannot read atlas %ls\n", manifest.atlasPath[formIndex].c_str());
    return false;
  }
  out.loader = std::make_unique<DirectTextureLoader>(renderer);
  std::wstring atlasDirectory = manifest.atlasPath[formIndex];
  size_t slash = atlasDirectory.find_last_of(L"\\/");
  if (slash != std::wstring::npos) atlasDirectory.resize(slash);
  std::string directory = narrow(atlasDirectory);
  out.atlas = new spine::Atlas(atlasText.c_str(), static_cast<int>(atlasText.size()),
                               directory.c_str(), out.loader.get(), true);
  out.texture = nullptr;
  auto& pages = out.atlas->getPages();
  if (!pages.size()) {
    PETLOG("pet: atlas has no pages\n");
    return false;
  }
  out.texture = static_cast<Texture2D*>(pages[0]->getRendererObject());
  for (size_t p = 0; p < pages.size(); ++p)
    if (!pages[p]->getRendererObject()) {
      PETLOG("pet: atlas page has no texture\n");
      return false;
    }

  std::vector<unsigned char> binary;
  if (!readFileBytes(manifest.skelPath[formIndex], binary)) {
    PETLOG("pet: cannot read skeleton %ls\n", manifest.skelPath[formIndex].c_str());
    return false;
  }
  if (!compatible(binary)) {
    fprintf(stderr, "Invalid skeleton or unsupported Spine version: %ls\n",
            manifest.skelPath[formIndex].c_str());
    return false;
  }
  spine::SkeletonBinary reader(new spine::AtlasAttachmentLoader(out.atlas), true);
  out.data = reader.readSkeletonData(binary.data(), static_cast<int>(binary.size()));
  if (!out.data) {
    PETLOG("pet: skeleton parse failed: %s\n", reader.getError().buffer());
    return false;
  }
  {
    int counts[4] = {0, 0, 0, 0};
    auto& slots = out.data->getSlots();
    for (size_t i = 0; i < slots.size(); ++i) {
      int mode = static_cast<int>(slots[i]->getBlendMode());
      if (mode >= 0 && mode < 4) counts[mode]++;
    }
    PETLOG("pet: model %d slots=%zu blend[normal=%d add=%d mul=%d screen=%d]\n", formIndex,
           slots.size(), counts[0], counts[1], counts[2], counts[3]);
  }

  std::vector<std::string> clips;
  auto& animations = out.data->getAnimations();
  for (size_t i = 0; i < animations.size(); ++i)
    clips.emplace_back(animations[i]->getName().buffer());
  const bool playable = resolveClips(manifest, formIndex, clips);
  for (const auto& clip : clips) {
    const auto& mapping = manifest.animations[formIndex];
    if (std::none_of(mapping.begin(), mapping.end(), [&](auto& kv) { return kv.second == clip; }))
      manifest.unmapped[formIndex].push_back(clip);
  }
  if (!playable) return true;
  auto& slots = out.data->getSlots();
  std::vector<int> all, head, ears;
  for (size_t i = 0; i < slots.size(); ++i) {
    std::string name = slots[i]->getName().buffer();
    auto matches = [&](const auto& names, const char* fallback) {
      return names.empty() ? name.find(fallback) != std::string::npos
                           : std::find(names.begin(), names.end(), name) != names.end();
    };
    if (matches(manifest.bodySlots, "Body") &&
        (!manifest.bodySlots.empty() || name.find("Bag") == name.npos))
      out.body.push_back(int(i));
    if (matches(manifest.headSlots, "Head")) head.push_back(int(i));
    if (matches(manifest.earSlots, "Ear")) ears.push_back(int(i));
    all.push_back(int(i));
  }
  if (out.body.empty()) out.body = head.empty() ? all : head;

  // Only independent base poses have distinct registration. Combat clips form
  // one authored sequence, so they all inherit the first playable idle's offset.
  const int first = manifest.caps.first(Form(formIndex));
  const auto& idle = manifest.caps.idle[first];
  const auto& names = manifest.animations[formIndex];
  std::vector<float> buffer;
  struct Sample {
    Anchor offset;
    Bounds head, body, ears;
  };
  std::map<std::string, Sample> sampled;
  auto sample = [&](const std::string& name, bool markers) -> const Sample& {
    auto [it, inserted] = sampled.try_emplace(name);
    auto& result = it->second;
    if (!inserted) return result;
    auto* clip = out.data->findAnimation(name.c_str());
    spine::Skeleton probe(out.data);
    auto* hip = probe.findBone(manifest.hipBone.c_str());
    auto* root = manifest.limitRoot ? probe.findBone(manifest.rootBone.c_str()) : nullptr;
    spine::AnimationStateData data(out.data);
    spine::AnimationState state(&data);
    state.setAnimation(0, clip, false);
    Anchor sum{};
    int count = 0;
    const int samples = std::clamp(int(clip->getDuration() * 12), 4, 40);
    for (int n = 0; n < samples; ++n) {
      if (n) state.update(clip->getDuration() / samples);
      state.apply(probe);
      limitRoot(root, manifest.rootClamp);
      probe.updateWorldTransform();
      // Reserve the whole idle envelope, independent of the live frame or a one-shot action.
      if (markers) {
        result.head.include(measure(probe, head, buffer));
        result.ears.include(measure(probe, ears, buffer));
        if (!result.head.valid()) result.body.include(measure(probe, out.body, buffer));
      }
      if (hip && hip->isActive()) {
        sum.x += hip->getWorldX();
        sum.y += hip->getWorldY();
      } else {
        const auto b = measure(probe, out.body, buffer);
        if (!b.valid()) continue;
        sum.x += (b.minX + b.maxX) * .5f;
        sum.y += (b.minY + b.maxY) * .5f;
      }
      ++count;
    }
    if (count)
      result.offset = {-sum.x / count, kHipHeight * manifest.referenceHeight - sum.y / count};
    return result;
  };
  const auto shared = sample(names.at(idle), true).offset;
  // Visit idle clips first, so aliases reuse both their body offset and their bounds.
  for (int i = first; i < (formIndex ? 7 : 3); ++i) {
    if (!manifest.caps.has(i)) continue;
    const auto& key = manifest.caps.idle[i];
    const auto& pose = sample(names.at(key), true);
    const auto offset = formIndex ? shared : pose.offset;
    const auto& b = pose.head.valid() ? pose.head : pose.body;
    auto& fixed = out.markers[key];
    if (b.valid()) {
      fixed.dot = {b.maxX + offset.x, b.maxY + offset.y};
      fixed.card = {(b.minX + b.maxX) * .5f + offset.x,
                    std::max(b.maxY, pose.ears.maxY) + offset.y};
    } else {
      fixed.dot = fixed.card = {0, manifest.referenceHeight * .74f};
    }
  }
  for (const auto& [key, clip] : names) {
    out.offsets[key] = formIndex ? shared : sample(clip, false).offset;
  }
  return true;
}

bool SpinePlayer::load(Renderer& renderer, OperatorManifest& manifest, Form initialForm) {
  manifest_ = &manifest;
  manifest.caps = {};
  manifest.unmapped[0].clear();
  manifest.unmapped[1].clear();
  for (int i = 0; i < 2; ++i)
    if (!manifest.skelPath[i].empty() && !loadModel(renderer, manifest, i, models_[i]))
      return false;
  if (manifest.caps.first(initialForm) < 0) initialForm = Form(1 - int(initialForm));
  if (manifest.caps.first(initialForm) < 0) {
    fprintf(stderr, "No supported idle animation in %s\n", manifest.id.c_str());
    return false;
  }
  listener_.player = this;
  form_ = initialForm;
  setModel(initialForm);
  ready_ = true;
  return true;
}

void SpinePlayer::setViewport(int widthPixels, int heightPixels, float dpiScale) {
  viewportWidth_ = std::max(1, widthPixels);
  viewportHeight_ = std::max(1, heightPixels);
  dpi_ = dpiScale;
  bottomMargin_ = 8.0f * dpiScale;
  zoom_ = (manifest_->referenceHeight * 1.08f) / static_cast<float>(viewportHeight_);
  updateMarkers();
}

void SpinePlayer::setModel(Form form) {
  form_ = form;
  activeEntry_ = nullptr;
  const Model& model = models_[form == Form::Base ? 0 : 1];
  if (!model.data) return;
  if (skeleton_) delete skeleton_;
  skeleton_ = new spine::Skeleton(model.data);
  skeleton_->setToSetupPose();
  root_ = manifest_->limitRoot ? skeleton_->findBone(manifest_->rootBone.c_str()) : nullptr;
  hip_ = skeleton_->findBone(manifest_->hipBone.c_str());
  if (state_) delete state_;
  if (stateData_) delete stateData_;
  stateData_ = new spine::AnimationStateData(model.data);
  state_ = new spine::AnimationState(stateData_);
  state_->setListener(&listener_);
}

void SpinePlayer::play(const PetPlan& plan) {
  if (!ready_ || !manifest_) return;
  PetPlan filtered;
  filtered.steps.reserve(plan.steps.size());
  for (const Step& step : plan.steps) {
    const auto& animations = manifest_->animations[step.model == Form::Base ? 0 : 1];
    if (animations.find(step.anim) != animations.end()) filtered.steps.push_back(step);
  }
  if (filtered.steps.empty() || !filtered.steps.back().loop) return;
  if (!models_[int(filtered.steps.back().model)].markers.count(plan.idleKey)) return;
  filtered.idleKey = plan.idleKey;
  plan_ = std::move(filtered);
  updateMarkers();
  stepIndex_ = 0;
  playStep(0);
}

void SpinePlayer::setLayout(PetLayout layout) {
  layout_ = std::move(layout);
  if (!plan_.steps.empty()) updatePlacement(true);
  updateMarkers();
}

void SpinePlayer::updatePlacement(bool snap) {
  placementDirty_ = true;
  const auto& step = plan_.steps[stepIndex_];
  auto entry = layout_.states.find(step.anim);
  if (entry == layout_.states.end() && step.model == plan_.steps.back().model)
    entry = layout_.states.find(plan_.steps.back().anim);
  const auto body = entry == layout_.states.end() ? LayoutState{} : entry->second;
  const auto& offset = models_[int(step.model)].offsets.at(step.anim);
  desiredOffset_ = {offset.x + body.bodyX, offset.y + body.bodyY};
  startOffset_ = snap ? desiredOffset_ : bodyOffset_;
}

void SpinePlayer::playStep(int index) {
  if (!state_ || !manifest_) return;
  const Step& step = plan_.steps[static_cast<size_t>(index)];
  auto animationId = [](Form form, const std::string& key) {
    return (form == Form::Base ? "base/" : "battle/") + key;
  };
  transition_ = LayoutTransition{};
  if (!currentAnimation_.empty()) {
    const auto key =
        animationId(form_, currentAnimation_) + ">" + animationId(step.model, step.anim);
    auto pair = layout_.transitions.find(key);
    if (pair != layout_.transitions.end()) {
      transition_ = pair->second;
    } else if (auto preset = manifest_->transitions.find(key);
               preset != manifest_->transitions.end()) {
      transition_ = preset->second;
    }
  }
  transitionStart_ = transitionOffset_;
  transitionElapsed_ = 0.0f;
  stepComplete_ = false;
  const bool snap = currentAnimation_.empty() || step.model != form_;
  if (step.model != form_) setModel(step.model);
  updatePlacement(snap);
  const auto& animations = manifest_->animations[step.model == Form::Base ? 0 : 1];
  auto it = animations.find(step.anim);
  if (it == animations.end()) return;
  spine::TrackEntry* entry = state_->setAnimation(0, it->second.c_str(), step.loop);
  entry->setMixDuration(transition_.mix);
  currentAnimation_ = step.anim;
  bool isLast = index == static_cast<int>(plan_.steps.size()) - 1;
  if (step.loop) {
    activeEntry_ = nullptr;
    if (isLast && onIdle_) onIdle_();
  } else {
    activeEntry_ = entry;
  }
}

void SpinePlayer::advance() {
  int next = stepIndex_ + 1;
  if (next >= static_cast<int>(plan_.steps.size())) {
    activeEntry_ = nullptr;
    if (onIdle_) onIdle_();
    return;
  }
  stepIndex_ = next;
  playStep(next);
}

void SpinePlayer::onComplete(spine::AnimationState* state, spine::TrackEntry* entry) {
  if (state == state_ && entry == activeEntry_ && entry) stepComplete_ = true;
}

void SpinePlayer::Listener::callback(spine::AnimationState* state, spine::EventType type,
                                     spine::TrackEntry* entry, spine::Event*) {
  if (player && type == spine::EventType_Complete) player->onComplete(state, entry);
}

void SpinePlayer::update(float deltaSeconds) {
  if (!ready_ || !skeleton_ || !state_) return;
  // Switching models can destroy the AnimationState that delivered Complete.
  if (stepComplete_) {
    stepComplete_ = false;
    advance();
  }
  const float dt = std::min(deltaSeconds, 0.05f);
  state_->update(dt);
  state_->apply(*skeleton_);
  limitRoot(root_, manifest_->rootClamp);
  if (placementDirty_) {
    transitionElapsed_ += dt;
    const float t = transition_.mix > 0 ? std::min(1.f, transitionElapsed_ / transition_.mix) : 1.f;
    // Match Spine's linear pose mix. Once complete, no tracking or recentering
    // takes place, even when the animation loops.
    bodyOffset_ = desiredOffset_;
    transitionOffset_ = {transition_.x, transition_.y};
    if (t < 1.f) {
      bodyOffset_.x = startOffset_.x + (desiredOffset_.x - startOffset_.x) * t;
      bodyOffset_.y = startOffset_.y + (desiredOffset_.y - startOffset_.y) * t;
      const float blend = t * t * (3 - 2 * t);
      transitionOffset_.x = transitionStart_.x + (transition_.x - transitionStart_.x) * blend;
      transitionOffset_.y = transitionStart_.y + (transition_.y - transitionStart_.y) * blend;
    }
    skeleton_->setX((bodyOffset_.x + transitionOffset_.x) * facing_);
    skeleton_->setY(bodyOffset_.y + transitionOffset_.y);
    skeleton_->setScaleX(static_cast<float>(facing_));
    placementDirty_ = t < 1.f;
  }
  skeleton_->updateWorldTransform();
}

void SpinePlayer::printPlacement() const {
  float x, y;
  worldToScreen(0, kHipHeight * manifest_->referenceHeight, x, y);
  printf("anchor %.3f %.3f\n", x, y);
  if (dotScreenPosition(x, y)) printf("dot %.3f %.3f\n", x, y);
  if (cardAnchor(x, y)) printf("card %.3f %.3f\n", x, y);
  printf("offset %.3f %.3f\n", skeleton_->getX(), skeleton_->getY());
  if (hip_) {
    worldToScreen(hip_->getWorldX(), hip_->getWorldY(), x, y);
    printf("hip %.3f %.3f\n", x, y);
  }
  std::vector<float> buffer;
  const auto b = measure(*skeleton_, models_[int(form_)].body, buffer);
  if (b.valid()) {
    worldToScreen((b.minX + b.maxX) * .5f, (b.minY + b.maxY) * .5f, x, y);
    printf("body %.2f %.2f\n", x, y);
  }
}

void SpinePlayer::updateMarkers() {
  if (plan_.steps.empty()) return;
  const auto& model = models_[int(plan_.steps.back().model)];
  const auto& fixed = model.markers.at(plan_.idleKey);
  const auto it = layout_.states.find(plan_.idleKey);
  const auto layout = it == layout_.states.end() ? LayoutState{} : it->second;
  if (layout.hasDot) {
    worldToScreen(layout.dotX * facing_, layout.dotY, dot_.x, dot_.y);
  } else {
    worldToScreen((fixed.dot.x + layout.bodyX) * facing_, fixed.dot.y + layout.bodyY,
                  dot_.x, dot_.y);
    dot_.x += facing_ * dpi_ * 14;
    dot_.y -= dpi_ * 4;
  }
  if (layout.hasCard) {
    worldToScreen(layout.cardX * facing_, layout.cardY, card_.x, card_.y);
  } else {
    worldToScreen((fixed.card.x + layout.bodyX) * facing_, fixed.card.y + layout.bodyY,
                  card_.x, card_.y);
  }
}

void SpinePlayer::render(Renderer& renderer) {
  if (!ready_ || !skeleton_ || !manifest_) return;
  const float width = static_cast<float>(viewportWidth_);
  const float height = static_cast<float>(viewportHeight_);
  const float cameraX = 0.0f;
  const float cameraY = zoom_ * height * 0.5f - zoom_ * bottomMargin_;
  screenLeft_ = FLT_MAX;
  screenTop_ = FLT_MAX;
  screenRight_ = -FLT_MAX;
  screenBottom_ = -FLT_MAX;

  auto toScreenX = [&](float worldX) { return width * 0.5f + (worldX - cameraX) / zoom_; };
  auto toScreenY = [&](float worldY) { return height * 0.5f - (worldY - cameraY) / zoom_; };

  auto& worldVertices = worldVertices_;
  float regionUV[8];
  static const unsigned short quadIndices[] = {0, 1, 2, 2, 3, 0};
  auto& vertices = vertices_;
  auto& clippedIndices = clippedIndices_;
  auto& polygonIn = polygonIn_;
  auto& polygonOut = polygonOut_;

  const Model& model = models_[form_ == Form::Base ? 0 : 1];
  if (!model.texture) return;

  hitVertices_.clear();
  hitIndices_.clear();
  hitRanges_.clear();
  auto recordTriangles = [&](const std::vector<Vertex>& verts,
                             const unsigned short* indices, size_t count) {
    HitRange range{
        hitVertices_.size(), hitIndices_.size(), count, FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (const auto& v : verts) {
      range.left = std::min(range.left, v.x);
      range.right = std::max(range.right, v.x);
      range.top = std::min(range.top, v.y);
      range.bottom = std::max(range.bottom, v.y);
      hitVertices_.push_back({v.x, v.y});
    }
    hitIndices_.insert(hitIndices_.end(), indices, indices + count);
    screenLeft_ = std::min(screenLeft_, range.left);
    screenRight_ = std::max(screenRight_, range.right);
    screenTop_ = std::min(screenTop_, range.top);
    screenBottom_ = std::max(screenBottom_, range.bottom);
    hitRanges_.push_back(range);
  };

  clipPolygon_.clear();
  clipEndSlot_ = nullptr;
  float clipOrientation = 1.0f;

  auto beginClip = [&](spine::Slot& clipSlot, spine::ClippingAttachment* clip) {
    size_t length = clip->getWorldVerticesLength();
    if (length < 6) return;
    clipPolygon_.resize(length);
    clip->computeWorldVertices(clipSlot, 0, length, clipPolygon_.data(), 0, 2);
    float area2 = 0.0f;
    size_t count = length / 2;
    for (size_t i = 0; i < count; ++i) {
      size_t j = (i + 1) % count;
      area2 += clipPolygon_[i * 2] * clipPolygon_[j * 2 + 1] -
               clipPolygon_[j * 2] * clipPolygon_[i * 2 + 1];
    }
    clipOrientation = area2 >= 0.0f ? 1.0f : -1.0f;
    clipEndSlot_ = clip->getEndSlot();
  };

  auto endClipIfNeeded = [&](spine::Slot& slot) {
    if (clipEndSlot_ && &slot.getData() == clipEndSlot_) {
      clipPolygon_.clear();
      clipEndSlot_ = nullptr;
    }
  };

  auto clipTriangle = [&](const ClipVertex& a, const ClipVertex& b, const ClipVertex& c) {
    polygonIn.clear();
    polygonIn.push_back(a);
    polygonIn.push_back(b);
    polygonIn.push_back(c);
    size_t count = clipPolygon_.size() / 2;
    for (size_t edge = 0; edge < count && !polygonIn.empty(); ++edge) {
      float ax = clipPolygon_[edge * 2];
      float ay = clipPolygon_[edge * 2 + 1];
      size_t nextEdge = (edge + 1) % count;
      float bx = clipPolygon_[nextEdge * 2];
      float by = clipPolygon_[nextEdge * 2 + 1];
      polygonOut.clear();
      size_t size = polygonIn.size();
      for (size_t i = 0; i < size; ++i) {
        const ClipVertex& current = polygonIn[i];
        const ClipVertex& previous = polygonIn[(i + size - 1) % size];
        float dc = ((bx - ax) * (current.y - ay) - (by - ay) * (current.x - ax)) * clipOrientation;
        float dp =
            ((bx - ax) * (previous.y - ay) - (by - ay) * (previous.x - ax)) * clipOrientation;
        bool currentInside = dc >= -0.0001f;
        bool previousInside = dp >= -0.0001f;
        if (currentInside) {
          if (!previousInside) {
            float t = dp / (dp - dc);
            polygonOut.push_back({previous.x + (current.x - previous.x) * t,
                                  previous.y + (current.y - previous.y) * t,
                                  previous.u + (current.u - previous.u) * t,
                                  previous.v + (current.v - previous.v) * t});
          }
          polygonOut.push_back(current);
        } else if (previousInside) {
          float t = dp / (dp - dc);
          polygonOut.push_back({previous.x + (current.x - previous.x) * t,
                                previous.y + (current.y - previous.y) * t,
                                previous.u + (current.u - previous.u) * t,
                                previous.v + (current.v - previous.v) * t});
        }
      }
      polygonIn.swap(polygonOut);
    }
    if (polygonIn.size() < 3) return;
    unsigned short base = static_cast<unsigned short>(vertices.size());
    for (const ClipVertex& vertex : polygonIn) {
      Vertex out;
      out.x = toScreenX(vertex.x);
      out.y = toScreenY(vertex.y);
      out.u = vertex.u;
      out.v = vertex.v;
      out.r = 0.0f;
      out.g = 0.0f;
      out.b = 0.0f;
      out.a = 0.0f;
      vertices.push_back(out);
    }
    for (size_t i = 1; i + 1 < polygonIn.size(); ++i) {
      clippedIndices.push_back(static_cast<unsigned short>(base));
      clippedIndices.push_back(static_cast<unsigned short>(base + i));
      clippedIndices.push_back(static_cast<unsigned short>(base + i + 1));
    }
  };

  auto& drawOrder = skeleton_->getDrawOrder();
  for (size_t step = 0; step < drawOrder.size(); ++step) {
    size_t index = reverseOrder_ ? drawOrder.size() - 1 - step : step;
    spine::Slot* slot = drawOrder[index];
    if (!slot->getBone().isActive()) {
      endClipIfNeeded(*slot);
      continue;
    }
    if (!slotFilter_.empty() &&
        std::string(slot->getData().getName().buffer()).find(slotFilter_) == std::string::npos) {
      endClipIfNeeded(*slot);
      continue;
    }
    spine::Attachment* attachment = slot->getAttachment();
    if (!attachment) {
      endClipIfNeeded(*slot);
      continue;
    }
    if (attachment->getRTTI().instanceOf(spine::ClippingAttachment::rtti)) {
      beginClip(*slot, static_cast<spine::ClippingAttachment*>(attachment));
      continue;
    }
    const spine::Color& slotColor = slot->getColor();
    if (slotColor.a > 0.0f) {
      float r = slotColor.r;
      float g = slotColor.g;
      float b = slotColor.b;
      float a = slotColor.a;
      bool renderable = true;
      auto* texture = model.texture;
      const float* uvPairs = regionUV;
      const unsigned short* indices = quadIndices;
      size_t indexCount = 6;
      if (attachment->getRTTI().instanceOf(spine::RegionAttachment::rtti)) {
        auto* region = static_cast<spine::RegionAttachment*>(attachment);
        if (auto* part = static_cast<spine::AtlasRegion*>(region->getRendererObject()))
          texture = static_cast<Texture2D*>(part->page->getRendererObject());
        worldVertices.resize(8);
        region->computeWorldVertices(slot->getBone(), worldVertices.data(), 0, 2);
        auto& uvs = region->getUVs();
        static const int uvOrder[4] = {6, 0, 2, 4};
        for (int v = 0; v < 4; ++v) {
          regionUV[v * 2] = uvs[uvOrder[v]];
          regionUV[v * 2 + 1] = uvs[uvOrder[v] + 1];
        }
        const spine::Color& regionColor = region->getColor();
        r *= regionColor.r;
        g *= regionColor.g;
        b *= regionColor.b;
        a *= regionColor.a;
      } else if (attachment->getRTTI().instanceOf(spine::MeshAttachment::rtti)) {
        auto* mesh = static_cast<spine::MeshAttachment*>(attachment);
        if (auto* part = static_cast<spine::AtlasRegion*>(mesh->getRendererObject()))
          texture = static_cast<Texture2D*>(part->page->getRendererObject());
        size_t length = mesh->getWorldVerticesLength();
        if (!length) {
          endClipIfNeeded(*slot);
          continue;
        }
        worldVertices.resize(length);
        mesh->computeWorldVertices(*slot, 0, length, worldVertices.data(), 0, 2);
        auto& uvs = mesh->getUVs();
        uvPairs = uvs.buffer();
        auto& triangles = mesh->getTriangles();
        indices = triangles.buffer();
        indexCount = triangles.size();
        const spine::Color& meshColor = mesh->getColor();
        r *= meshColor.r;
        g *= meshColor.g;
        b *= meshColor.b;
        a *= meshColor.a;
      } else {
        renderable = false;
      }

      if (renderable) {
        Blend blend =
            blendForSlot(slot) == spine::BlendMode_Additive ? Blend::Additive : Blend::Normal;
        size_t vertexCount = worldVertices.size() / 2;
        vertices.clear();
        clippedIndices.clear();
        if (clipPolygon_.empty()) {
          vertices.resize(vertexCount);
          for (size_t v = 0; v < vertexCount; ++v) {
            vertices[v].x = toScreenX(worldVertices[v * 2]);
            vertices[v].y = toScreenY(worldVertices[v * 2 + 1]);
            vertices[v].u = uvPairs[v * 2];
            vertices[v].v = uvPairs[v * 2 + 1];
            vertices[v].r = r;
            vertices[v].g = g;
            vertices[v].b = b;
            vertices[v].a = a;
          }
          renderer.draw(texture, blend, vertices.data(), static_cast<int>(vertexCount), indices,
                        static_cast<int>(indexCount));
          recordTriangles(vertices, indices, indexCount);
        } else {
          for (size_t t = 0; t + 2 < indexCount; t += 3) {
            ClipVertex a{worldVertices[indices[t] * 2], worldVertices[indices[t] * 2 + 1],
                         uvPairs[indices[t] * 2], uvPairs[indices[t] * 2 + 1]};
            ClipVertex b{worldVertices[indices[t + 1] * 2], worldVertices[indices[t + 1] * 2 + 1],
                         uvPairs[indices[t + 1] * 2], uvPairs[indices[t + 1] * 2 + 1]};
            ClipVertex c{worldVertices[indices[t + 2] * 2], worldVertices[indices[t + 2] * 2 + 1],
                         uvPairs[indices[t + 2] * 2], uvPairs[indices[t + 2] * 2 + 1]};
            clipTriangle(a, b, c);
          }
          if (!vertices.empty() && !clippedIndices.empty()) {
            for (Vertex& vertex : vertices) {
              vertex.r = r;
              vertex.g = g;
              vertex.b = b;
              vertex.a = a;
            }
            renderer.draw(texture, blend, vertices.data(), static_cast<int>(vertices.size()),
                          clippedIndices.data(), static_cast<int>(clippedIndices.size()));
            recordTriangles(vertices, clippedIndices.data(), clippedIndices.size());
          }
        }
      }
    }
    endClipIfNeeded(*slot);
  }
  clipPolygon_.clear();
  clipEndSlot_ = nullptr;
}

void SpinePlayer::setFacing(int facing) {
  if (facing == facing_) return;
  facing_ = facing < 0 ? -1 : 1;
  placementDirty_ = true;
  updateMarkers();
}

bool SpinePlayer::hitTest(float clientX, float clientY) const {
  if (screenRight_ <= screenLeft_) return false;
  if (clientX < screenLeft_ - 6.0f || clientX > screenRight_ + 6.0f ||
      clientY < screenTop_ - 6.0f || clientY > screenBottom_ + 6.0f) {
    return false;
  }
  for (const auto& range : hitRanges_) {
    if (clientX < range.left || clientX > range.right || clientY < range.top ||
        clientY > range.bottom)
      continue;
    for (size_t i = range.index; i + 2 < range.index + range.count; i += 3) {
      auto a = hitVertices_[range.vertex + hitIndices_[i]];
      auto b = hitVertices_[range.vertex + hitIndices_[i + 1]];
      auto c = hitVertices_[range.vertex + hitIndices_[i + 2]];
      float ax = a.x, ay = a.y, bx = b.x, by = b.y, cx = c.x, cy = c.y;
      float d1 = (bx - ax) * (clientY - ay) - (by - ay) * (clientX - ax);
      float d2 = (cx - bx) * (clientY - by) - (cy - by) * (clientX - bx);
      float d3 = (ax - cx) * (clientY - cy) - (ay - cy) * (clientX - cx);
      if ((d1 >= 0.0f && d2 >= 0.0f && d3 >= 0.0f) || (d1 <= 0.0f && d2 <= 0.0f && d3 <= 0.0f)) {
        return true;
      }
    }
  }
  return false;
}

void SpinePlayer::screenToWorld(float screenX, float screenY, float& worldX, float& worldY) const {
  float cameraX = 0.0f;
  float cameraY = zoom_ * viewportHeight_ * 0.5f - zoom_ * bottomMargin_;
  worldX = cameraX + (screenX - viewportWidth_ * 0.5f) * zoom_;
  worldY = cameraY - (screenY - viewportHeight_ * 0.5f) * zoom_;
}

void SpinePlayer::worldToScreen(float worldX, float worldY, float& screenX, float& screenY) const {
  float cameraX = 0.0f;
  float cameraY = zoom_ * viewportHeight_ * 0.5f - zoom_ * bottomMargin_;
  screenX = viewportWidth_ * 0.5f + (worldX - cameraX) / zoom_;
  screenY = viewportHeight_ * 0.5f - (worldY - cameraY) / zoom_;
}

bool SpinePlayer::dotScreenPosition(float& screenX, float& screenY) const {
  if (plan_.steps.empty()) return false;
  screenX = std::clamp(dot_.x, 12 * dpi_, std::max(12 * dpi_, viewportWidth_ - 12 * dpi_));
  screenY = std::clamp(dot_.y, 12 * dpi_, std::max(12 * dpi_, viewportHeight_ - 12 * dpi_));
  return true;
}

bool SpinePlayer::cardAnchor(float& centerX, float& lineY) const {
  centerX = card_.x;
  lineY = card_.y;
  return !plan_.steps.empty();
}

void SpinePlayer::dumpAnimation(const std::string& petKey) {
  if (!manifest_) return;
  for (int m = 0; m < 2; ++m) {
    auto it = manifest_->animations[m].find(petKey);
    if (it == manifest_->animations[m].end()) continue;
    const Model& model = models_[m];
    if (!model.data) continue;
    spine::Skeleton skeleton(model.data);
    spine::AnimationStateData stateData(model.data);
    spine::AnimationState state(&stateData);
    state.setAnimation(0, it->second.c_str(), true);
    printf("== %s model=%d animation=%s\n", petKey.c_str(), m, it->second.c_str());
    auto describe = [&]() {
      std::string out;
      auto& slots = skeleton.getSlots();
      auto& order = skeleton.getDrawOrder();
      std::map<spine::Slot*, int> orderIndex;
      for (size_t i = 0; i < order.size(); ++i) orderIndex[order[i]] = static_cast<int>(i);
      for (size_t i = 0; i < slots.size(); ++i) {
        std::string name = slots[i]->getData().getName().buffer();
        if (name.find("Eye") == std::string::npos && name.find("Brow") == std::string::npos)
          continue;
        spine::Attachment* attachment = slots[i]->getAttachment();
        std::string extra;
        if ((name == "F_L_Eyeball_A" || name == "F_L_C_Eye_B" || name == "F_L_U_Eye_A") &&
            attachment) {
          if (attachment->getRTTI().instanceOf(spine::MeshAttachment::rtti)) {
            auto* mesh = static_cast<spine::MeshAttachment*>(attachment);
            size_t length = mesh->getWorldVerticesLength();
            std::vector<float> verts(length);
            mesh->computeWorldVertices(*slots[i], 0, length, verts.data(), 0, 2);
            float minY = 1e9f, maxY = -1e9f, minX = 1e9f, maxX = -1e9f;
            for (size_t v = 0; v + 1 < length; v += 2) {
              minX = std::min(minX, verts[v]);
              maxX = std::max(maxX, verts[v]);
              minY = std::min(minY, verts[v + 1]);
              maxY = std::max(maxY, verts[v + 1]);
            }
            char tmp[64];
            snprintf(tmp, sizeof(tmp), "[mesh n=%zu tri=%zu deform=%zu %.1fx%.1f] ", length / 2,
                     mesh->getTriangles().size(), slots[i]->getDeform().size(), maxX - minX,
                     maxY - minY);
            extra = tmp;
            if (name == "F_L_Eyeball_A" && slots[i]->getDeform().size()) {
              char more[128];
              snprintf(more, sizeof(more), "[d0=%.1f d1=%.1f d2=%.1f d3=%.1f] ",
                       slots[i]->getDeform()[0], slots[i]->getDeform()[1], slots[i]->getDeform()[2],
                       slots[i]->getDeform()[3]);
              extra += more;
            }
          } else if (attachment->getRTTI().instanceOf(spine::RegionAttachment::rtti)) {
            auto* region = static_cast<spine::RegionAttachment*>(attachment);
            float verts[8];
            region->computeWorldVertices(slots[i]->getBone(), verts, 0, 2);
            char tmp[64];
            snprintf(tmp, sizeof(tmp), "[region %.1fx%.1f] ", std::abs(verts[0] - verts[4]),
                     std::abs(verts[1] - verts[5]));
            extra = tmp;
          }
        }
        char buffer[256];
        snprintf(buffer, sizeof(buffer), "%s=%s(a=%.2f,z=%d)%s ", name.c_str(),
                 attachment ? attachment->getName().buffer() : "-", slots[i]->getColor().a,
                 orderIndex[slots[i]], extra.c_str());
        out += buffer;
      }
      return out;
    };
    std::string last;
    std::string lastAll;
    for (int frame = 0; frame < 120; ++frame) {
      state.update(1.0f / 30.0f);
      state.apply(skeleton);
      skeleton.updateWorldTransform();
      {
        std::string all;
        auto& slots = skeleton.getSlots();
        for (size_t i = 0; i < slots.size(); ++i) {
          spine::Attachment* attachment = slots[i]->getAttachment();
          if (!attachment) continue;
          all += std::string(slots[i]->getData().getName().buffer()) + "=" +
                 attachment->getName().buffer() + " ";
        }
        if (all != lastAll) {
          printf("  ATTACH t=%.2f changed\n", frame / 30.0f);
          lastAll = all;
        }
      }
      std::string current = describe();
      if (current != last) {
        printf("  t=%.2f %s\n", frame / 30.0f, current.c_str());
        last = current;
      }
      if (frame == 0 || frame == 78) {
        std::string order;
        auto& drawOrder = skeleton.getDrawOrder();
        for (size_t i = 0; i < drawOrder.size(); ++i) {
          order += std::to_string(i) + ":" + drawOrder[i]->getData().getName().buffer() + " ";
        }
        printf("ORDER %s\n", order.c_str());
      }
    }
  }
}
