// Builds meshes/Settle/SettleSeat.nif: three hidden seat templates (BSDynamicTriShape, skinned 100% to
// "NPC Root [Root]", identity skin-to-bone, independent triangles, no shader). Settle clones one at runtime,
// rebinds its bone to the actor's NPC Root and writes the chair's triangles into the clone's dynamic data.
#include "NifFile.hpp"
#include <cstdio>
using namespace nifly;
static void AddTemplate(NifFile& nif, NiNode* root, const char* name, int triCount) {
  std::vector<Vector3> v; std::vector<Triangle> t; std::vector<Vector2> uv;
  for (int i = 0; i < triCount; ++i) {
    float x = float(i % 16) * 2.f, y = float(i / 16) * 2.f;
    v.push_back({x, y, 0}); v.push_back({x + 1, y, 0}); v.push_back({x, y + 1, 0});
    t.push_back(Triangle(uint16_t(i * 3), uint16_t(i * 3 + 1), uint16_t(i * 3 + 2)));
    uv.insert(uv.end(), 3, Vector2(0, 0));
  }
  auto block = std::make_unique<BSDynamicTriShape>();
  auto* s = block.get();
  s->name.get() = name;
  auto ver = nif.GetHeader().GetVersion();
  s->Create(ver, &v, &t, &uv, nullptr);
  root->childRefs.AddBlockRef(nif.GetHeader().AddBlock(std::move(block)));
  nif.CreateSkinning(s);
  nif.SetShapeBoneList(s, {"NPC Root [Root]"});
  MatTransform id; nif.SetShapeTransformSkinToBone(s, 0, id);
  for (uint16_t i = 0; i < v.size(); ++i) { std::vector<uint8_t> b{0}; std::vector<float> w{1.f}; nif.SetShapeVertWeights(name, i, b, w); }
  BoundingSphere bs(Vector3(0, 0, 0), 200.f); nif.SetShapeBoneBounds(name, 0, bs);
  s->UpdateBounds();
  nif.UpdateSkinPartitions(s);
  s->CalcDynamicData();
}
int main(int argc, char** argv) {
  NifFile nif; nif.Create(NiVersion::getSSE());
  auto* root = nif.GetRootNode(); root->name.get() = "SettleSeatTemplates";
  MatTransform id; nif.AddNode("NPC Root [Root]", id, root);
  AddTemplate(nif, root, "SettleSeat16", 16);
  AddTemplate(nif, root, "SettleSeat64", 64);
  AddTemplate(nif, root, "SettleSeat256", 256);
  if (nif.Save(argc > 1 ? argv[1] : "SettleSeat.nif")) { puts("save fail"); return 1; }
  NifFile chk; chk.Load(argc > 1 ? argv[1] : "SettleSeat.nif");
  for (auto* s : chk.GetShapes()) { std::vector<std::string> b; chk.GetShapeBoneList(s, b);
    auto* d = dynamic_cast<BSDynamicTriShape*>(s);
    printf("%s %s verts=%u tris=%u bones=%zu(%s) dyn=%zu shader=%p skinInst=%s\n", s->name.get().c_str(), s->GetBlockName(), s->GetNumVertices(), s->GetNumTriangles(), b.size(), b.empty()?"":b[0].c_str(), d? d->dynamicData.size():0, (void*)chk.GetShader(s), chk.GetHeader().GetBlock<NiObject>(s->SkinInstanceRef())->GetBlockName()); }
}
