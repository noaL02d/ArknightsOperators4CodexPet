#pragma once

#include <map>
#include <memory>
#include <functional>
#include <string>
#include <vector>

#include <spine/spine.h>

#include "pet_state.h"
#include "renderer.h"

#include "operator.h"

class SpinePlayer {
 public:
  ~SpinePlayer();

  bool load(Renderer& renderer, OperatorManifest& manifest, Form initialForm);
  void shutdown();

  void setViewport(int widthPixels, int heightPixels, float dpiScale);
  void play(const PetPlan& plan);
  void update(float deltaSeconds);
  void render(Renderer& renderer);

  void setFacing(int facing);
  bool hitTest(float clientX, float clientY) const;
  void screenToWorld(float screenX, float screenY, float& worldX, float& worldY) const;
  void worldToScreen(float worldX, float worldY, float& screenX, float& screenY) const;
  bool dotScreenPosition(float& screenX, float& screenY) const;
  bool cardAnchor(float& centerX, float& lineY) const;

  void printPlacement() const;
  Form form() const { return form_; }
  void setOnIdle(std::function<void()> callback) { onIdle_ = std::move(callback); }
  void dumpAnimation(const std::string& petKey);
  void setSlotFilter(std::string filter) { slotFilter_ = std::move(filter); }
  void setReverseOrder(bool reverse) { reverseOrder_ = reverse; }
  void setLayout(PetLayout layout);

 private:
  struct Anchor {
    float x = 0.0f;
    float y = 0.0f;
  };

  struct Model {
    spine::SkeletonData* data = nullptr;
    std::unique_ptr<spine::TextureLoader> loader;
    spine::Atlas* atlas = nullptr;
    Texture2D* texture = nullptr;
    std::map<std::string, Anchor> offsets;
    std::vector<int> body;
    std::vector<unsigned char> markers;
  };

  struct Listener : spine::AnimationStateListenerObject {
    SpinePlayer* player = nullptr;
    void callback(spine::AnimationState* state, spine::EventType type, spine::TrackEntry* entry,
                  spine::Event* event) override;
  };

  bool loadModel(Renderer& renderer, OperatorManifest& manifest, int formIndex, Model& out);
  void setModel(Form form);
  void playStep(int index);
  void advance();
  void onComplete(spine::AnimationState* state, spine::TrackEntry* entry);
  void updatePlacement(bool snap);
  void updateMarkers(float left, float right, float top, float earTop);

  const OperatorManifest* manifest_ = nullptr;
  Model models_[2];
  Form form_ = Form::Base;
  spine::Skeleton* skeleton_ = nullptr;
  spine::AnimationStateData* stateData_ = nullptr;
  spine::AnimationState* state_ = nullptr;
  spine::TrackEntry* activeEntry_ = nullptr;
  Listener listener_;

  PetPlan plan_;
  int stepIndex_ = 0;
  bool stepComplete_ = false;
  std::string currentAnimation_;
  LayoutTransition transition_;
  Anchor transitionStart_;
  Anchor transitionOffset_;
  float transitionElapsed_ = 0.0f;
  Anchor dot_, card_, startOffset_, bodyOffset_, desiredOffset_;
  float markerDelta_ = 0;
  float dpi_ = 1;
  bool positioned_ = false;
  bool placementDirty_ = true;
  spine::Bone* root_ = nullptr;
  LayoutState override_;
  spine::Bone* hip_ = nullptr;
  int facing_ = 1;
  bool ready_ = false;

  int viewportWidth_ = 1;
  int viewportHeight_ = 1;
  float bottomMargin_ = 8.0f;
  float zoom_ = 1.0f;

  float screenLeft_ = 0.0f;
  float screenTop_ = 0.0f;
  float screenRight_ = 0.0f;
  float screenBottom_ = 0.0f;

  std::function<void()> onIdle_;
  std::string slotFilter_;
  bool reverseOrder_ = false;
  std::vector<float> clipPolygon_;
  spine::SlotData* clipEndSlot_ = nullptr;
  struct ClipVertex {
    float x, y, u, v;
  };
  std::vector<float> worldVertices_;
  std::vector<Vertex> vertices_;
  std::vector<unsigned short> clippedIndices_;
  std::vector<ClipVertex> polygonIn_;
  std::vector<ClipVertex> polygonOut_;
  struct HitRange {
    size_t vertex, index, count;
    float left, top, right, bottom;
  };
  std::vector<Anchor> hitVertices_;
  std::vector<unsigned short> hitIndices_;
  std::vector<HitRange> hitRanges_;
  PetLayout layout_;
};
