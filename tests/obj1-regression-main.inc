
#include <fstream>
#include <iostream>
#include <noggit/formats/adt/UidRepairGeometry.hpp>

void require(bool condition, char const* message)
{
  if (!condition) throw std::runtime_error(message);
}

void checkSplitShadowWrites()
{
  using Bytes = std::vector<std::uint8_t>;
  constexpr auto mcsh = fourcc('M','C','S','H');
  constexpr auto mcnk = fourcc('M','C','N','K');
  constexpr auto unknown = fourcc('M','C','X','X');
  auto append = [](Bytes& bytes, Bytes const& chunk) { bytes.insert(bytes.end(), chunk.begin(), chunk.end()); };
  Bytes before(512), after(512);
  before.front() = 1;
  before.back() = 128;
  after.front() = 4;
  auto rewrite = [&](bool root, Bytes const& originalMask, Bytes const& desiredMask, ShadowEdit edit, bool hadTexShadow = false)
  {
    Bytes modern(root ? sizeof(MapChunkHeader) : 0);
    if (root)
    {
      MapChunkHeader header{};
      header.flags.flags.has_mcsh = !originalMask.empty();
      std::memcpy(modern.data(), &header, sizeof(header));
      append(modern, make_chunk(fourcc('M','C','V','T'), Bytes(580)));
      append(modern, make_chunk(fourcc('M','C','N','R'), Bytes(448)));
    }
    if (!originalMask.empty()) append(modern, make_chunk(mcsh, originalMask));
    append(modern, make_chunk(unknown, {1,2,3}));
    Bytes legacy(sizeof(MapChunkHeader));
    if (!desiredMask.empty())
    {
      MapChunkHeader header{};
      header.flags.flags.has_mcsh = true;
      std::memcpy(legacy.data(), &header, sizeof(header));
      append(legacy, make_chunk(mcsh, desiredMask));
    }
    auto output = rewrite_mcnk(modern, {mcnk, 0, 0, static_cast<unsigned>(modern.size())},
                               legacy, {mcnk, 0, 0, static_cast<unsigned>(legacy.size())}, root, &edit, hadTexShadow, nullptr);
    auto subs = parse_chunks(output, 8 + (root ? sizeof(MapChunkHeader) : 0), output.size(), "saved test MCNK");
    auto* rest = find_chunk(subs, unknown);
    require(rest && rest->size == 3 && output[rest->payload+2] == 3, "MCSH edit lost a neighboring subchunk");
    auto* mask = find_chunk(subs, mcsh);
    if (root)
    {
      MapChunkHeader saved{};
      std::memcpy(&saved, output.data() + 8, sizeof(saved));
      bool const expectedFlag = !originalMask.empty() || (edit != ShadowEdit::Preserve && !hadTexShadow && !desiredMask.empty());
      require(saved.flags.flags.has_mcsh == expectedFlag, "Native ROOT shadow flag changed unexpectedly");
    }
    return mask ? Bytes(output.begin()+mask->payload, output.begin()+mask->payload+mask->size) : Bytes{};
  };
  require(rewrite(true, {}, after, ShadowEdit::Tex0, true).empty(), "Existing unflagged TEX0 mask was duplicated in ROOT");
  for (bool root : {true, false})
  {
    auto const owner = root ? ShadowEdit::Root : ShadowEdit::Tex0;
    require(rewrite(root, before, {}, ShadowEdit::Preserve) == before, "Untouched native shadow bytes changed");
    require(rewrite(root, before, after, owner) == after, "Shadow edit did not reach its original owner");
    require(rewrite(root, before, {}, owner) == Bytes(512), "Clearing the last bit retained a shadow");
    require(rewrite(root, {}, after, ShadowEdit::Tex0) == (root ? Bytes{} : after), "New shadow did not stay in TEX0");
    require(rewrite(root, {}, after, ShadowEdit::Preserve).empty(), "An unrelated save duplicated the mask");
    bool rejected = false;
    try { rewrite(root, Bytes(511), after, owner); } catch (std::runtime_error const&) { rejected = true; }
    require(rejected, "Malformed shadow mask was accepted");
  }
}

void checkExtendedTerrainLayers()
{
  using Bytes = std::vector<std::uint8_t>;
  constexpr auto mcly = fourcc('M','C','L','Y'), mcal = fourcc('M','C','A','L');
  constexpr auto mcnk = fourcc('M','C','N','K'), mptx = fourcc('M','P','T','X');
  std::array<std::uint32_t, 16> old_ids{}, new_ids{};
  std::vector<ENTRY_MCLY> original(16), edited(16);
  Bytes old_alpha, new_alpha;
  for (unsigned i = 0; i < 16; ++i)
  {
    old_ids[i] = new_ids[15-i] = 1000+i;
    original[i].textureID = i;
    edited[i].textureID = 15-i;
    original[i].effectID = edited[i].effectID = 123+i;
    if (!i) continue;
    original[i].flags = FLAG_USE_ALPHA | FLAG_ALPHA_COMPRESSED;
    edited[i].flags = FLAG_USE_ALPHA;
    original[i].ofsAlpha = static_cast<unsigned>(old_alpha.size());
    edited[i].ofsAlpha = static_cast<unsigned>(new_alpha.size());
    for (unsigned n = 0; n < 4096;)
    {
      auto run = std::min(4096u-n, 127u);
      old_alpha.push_back(static_cast<std::uint8_t>(0x80u | run));
      old_alpha.push_back(static_cast<std::uint8_t>(i));
      n += run;
    }
    new_alpha.insert(new_alpha.end(),4096,static_cast<std::uint8_t>(i));
  }
  auto append = [](Bytes& b, Bytes const& c) { b.insert(b.end(), c.begin(), c.end()); };
  auto pack = [&](auto const& layers, Bytes const& alpha, bool withHeader) {
    Bytes out(withHeader ? sizeof(MapChunkHeader) : 0);
    append(out, make_chunk(mcly,record_bytes(layers)));
    append(out, make_chunk(mcal,alpha));
    return out;
  };
  auto input = pack(original, old_alpha, false);
  auto live = pack(edited, new_alpha, true);
  bool shadow = false;
  PredominantSlotChanges changes;
  TexturePaletteRemap palette{old_ids,new_ids};
  auto rewrite = [&](Bytes const& before, Bytes const& after, bool root, TexturePaletteRemap const* table) {
    return rewrite_mcnk(before,{mcnk,0,0,static_cast<unsigned>(before.size())},
                        after,{mcnk,0,0,static_cast<unsigned>(after.size())},root,nullptr,shadow,table,&changes);
  };
  auto output = rewrite(input,live,false,&palette);
  require(changes.layersPreserved, "Sorting the palette alone must preserve native texture records.");
  auto touched = new_alpha;
  touched.front() ^= 1;
  rewrite(input,pack(edited,touched,true),false,&palette);
  require(!changes.layersPreserved, "A painted alpha sample must invalidate native TEX0 reuse.");
  ++edited[3].effectID;
  rewrite(input,pack(edited,new_alpha,true),false,&palette);
  require(!changes.layersPreserved, "An effect change must invalidate native TEX0 reuse.");
  --edited[3].effectID;
  for (unsigned i = 0; i < original.size(); ++i) original[i].textureID = 15-i;
  require(output == make_chunk(mcnk,pack(original,old_alpha,false)) && !changes.moved,
          "16-layer save changed original compressed alpha or lost layer metadata.");
  auto saved = Bytes(output.begin()+8,output.end());
  TexturePaletteRemap same{new_ids,new_ids};
  require(rewrite(saved,live,false,&same) == output, "16-layer repeat save changed bytes.");
  std::swap(edited[7].textureID,edited[15].textureID);
  rewrite(input,pack(edited,new_alpha,true),false,&palette);
  require(changes.moved, "Palette-relative terrain slot reorder was not detected.");

  MapChunkHeader header{};
  header.doodadMapping[2]=0x9876;
  Bytes root(sizeof(header)), legacy(sizeof(header));
  std::memcpy(root.data(),&header,sizeof(header));
  append(root,make_chunk(fourcc('M','C','V','T'),Bytes(580)));
  append(root,make_chunk(fourcc('M','C','N','R'),Bytes(448)));
  Bytes factors(16);
  factors[5]=0x43;
  append(root,make_chunk(mptx,factors));
  bool rejected=false;
  try { rewrite(root,legacy,true,nullptr); }
  catch(std::runtime_error const& e) { rejected=std::string(e.what()).find("MPTX")!=std::string::npos; }
  require(rejected,"Unverified MPTX reorder was accepted.");
  changes={};
  auto unchanged=rewrite(root,legacy,true,nullptr);
  MapChunkHeader checked{};
  std::memcpy(&checked,unchanged.data()+8,sizeof(checked));
  require(checked.doodadMapping[2]==0x9876 && std::equal(factors.begin(),factors.end(),unchanged.end()-16),
          "Native MPTX and its base table did not survive the save.");
}

void checkMidnightPredominantRemap()
{
  using Bytes=std::vector<std::uint8_t>;
  constexpr auto mcnk=fourcc('M','C','N','K'), mptx=fourcc('M','P','T','X');
  // Harandar 2694_33_32, ROOT 5420732 / TEX0 5420735, MCNK (5,0), 12.1.5.70575.
  // All 64 MCAL texels in cell (7,4) select zero-based slot 4, ground effect 196517.
  std::array<std::uint8_t,16> base{170,90,170,106,170,170,128,10,63,0,255,0,255,3,255,0};
  Bytes factor{0,0,0,0,0,0,21,0,64,85,0,85,0,84,0,85};
  auto append=[](Bytes& b,Bytes const& c){b.insert(b.end(),c.begin(),c.end());};
  Bytes input(sizeof(MapChunkHeader)),legacy(sizeof(MapChunkHeader));
  std::copy(base.begin(),base.end(),input.begin()+64);
  append(input,make_chunk(fourcc('M','C','V','T'),Bytes(580)));
  append(input,make_chunk(fourcc('M','C','N','R'),Bytes(448)));
  append(input,make_chunk(mptx,factor));
  PredominantSlotChanges change{true,true,{0,1,2,4,3}};
  bool hadShadow=false;
  auto rewrite=[&](Bytes const& bytes) {
    return rewrite_mcnk(bytes,{mcnk,0,0,static_cast<unsigned>(bytes.size())},
      legacy,{mcnk,0,0,static_cast<unsigned>(legacy.size())},true,nullptr,hadShadow,nullptr,&change);
  };
  auto updated=rewrite(input);
  auto subs=parse_chunks(updated,8+sizeof(MapChunkHeader),updated.size(),"remapped ROOT");
  auto const* plane=find_chunk(subs,mptx);
  require(plane && plane->size==16,"Lost MPTX after the supported swap.");
  for (unsigned i=0;i<64;++i)
  {
    unsigned pos=i/4, shift=2*(i%4);
    unsigned was=((base[pos]>>shift)&3u)|(((factor[pos]>>shift)&3u)<<2);
    unsigned now=((updated[8+64+pos]>>shift)&3u)|(((updated[plane->payload+pos]>>shift)&3u)<<2);
    require(was < 5 && now==change.target[was],"Native 70575 factor was remapped to a different material.");
    if(i==4*8+7) require(was==4 && now==3,"Native one-hot reference cell did not cross slots 5 to 4.");
  }
  auto reverse=rewrite(Bytes(updated.begin()+8,updated.end()));
  require(std::equal(base.begin(),base.end(),reverse.begin()+8+64) &&
          std::equal(factor.begin(),factor.end(),reverse.end()-16),"A reverse swap failed to restore the reference bytes.");
  change.supported=false;
  bool refused=false;
  try {rewrite(input);} catch(std::runtime_error const&) {refused=true;}
  require(refused,"Unknown client build entered the 70575 MPTX remapper.");

  // Painting without reordering must update both planes, even if the old
  // high plane was absent or the destination had to be cleared by undo.
  change = {};
  change.supported = true;
  change.liveFactors.emplace().fill(0);
  (*change.liveFactors)[1] = 0x10;
  legacy[65] = 0x10;
  auto withoutPlane = Bytes(input.begin(),input.end()-24);
  for (auto const& source : {input, withoutPlane})
  {
    auto painted = rewrite(source);
    require(painted[8+65] == 0x10 && std::equal(change.liveFactors->begin(), change.liveFactors->end(), painted.end()-16),
            "Brush failed to write slot five to both ROOT planes");
    require(rewrite(Bytes(painted.begin()+8,painted.end())) == painted, "Repeated paint save changed bytes");
  }
  change.liveFactors->fill(0);
  legacy[65] = 0;
  auto cleared = rewrite(input);
  require(std::equal(change.liveFactors->begin(), change.liveFactors->end(), cleared.end()-16),
          "Undo retained a stale MPTX high bit");
  auto invalid = input;
  invalid.back() = 0xAA;
  refused = false;
  try { rewrite(invalid); } catch (std::runtime_error const&) { refused = true; }
  require(refused, "Paint overwrote an unknown factor plane");
  change = {};

  // NobleWoW 31_31 (15,9) had 11 authored layers and one factor-2 cell.
  // Empty-layer compaction leaves the material of old slot 8 in slot 4.
  constexpr auto mcly=fourcc('M','C','L','Y'), mcal=fourcc('M','C','A','L');
  std::array<std::uint32_t,11> ids{10,11,12,13,14,15,16,17,18,19,20};
  std::array<std::uint32_t,6> compactIds{10,11,12,13,18,19};
  auto makeTexture=[&](std::size_t count, std::size_t high, bool withHeader) {
    std::vector<ENTRY_MCLY> layers(count);
    Bytes alpha;
    for (unsigned layer=0; layer<count; ++layer)
    {
      layers[layer].textureID=layer;
      if (!layer) continue;
      layers[layer].flags=FLAG_USE_ALPHA;
      layers[layer].ofsAlpha=static_cast<unsigned>(alpha.size());
      alpha.insert(alpha.end(),4096,layer==high ? 42 : 0);
    }
    Bytes bytes(withHeader ? sizeof(MapChunkHeader) : 0);
    append(bytes,make_chunk(mcly,record_bytes(layers)));
    append(bytes,make_chunk(mcal,alpha));
    return bytes;
  };
  auto extendedTex=makeTexture(ids.size(),8,false);
  auto compactTex=makeTexture(compactIds.size(),4,true);
  TexturePaletteRemap palette{ids,compactIds,true};
  auto const compacted=rewrite_mcnk(extendedTex,{mcnk,0,0,static_cast<unsigned>(extendedTex.size())},
    compactTex,{mcnk,0,0,static_cast<unsigned>(compactTex.size())},false,nullptr,hadShadow,&palette,&change);
  require(change.supported && change.target[8]==4 && compacted.size()==compactTex.size()-sizeof(MapChunkHeader)+8,
          "70575 compaction did not retain the authored material.");
  Bytes extended(input.begin(),input.end()-16);
  std::fill_n(extended.begin()+64,16,0);
  factor.assign(16,0);
  factor[11]=0x08;
  append(extended,factor);
  auto migrated=rewrite(extended);
  auto const migratedSubs=parse_chunks(migrated,8+sizeof(MapChunkHeader),migrated.size(),"compacted ROOT");
  auto const* migratedPlane=find_chunk(migratedSubs,mptx);
  require(migratedPlane && migratedPlane->size==16 && migrated[migratedPlane->payload+11]==0x04 &&
          migrated[8+64+11]==0,"Valid source coverage did not disambiguate factor 2 during compaction.");
}

void checkRetailRootEdits()
{
  using Bytes = std::vector<std::uint8_t>;
  constexpr auto mcnk = fourcc('M','C','N','K');
  auto append = [](Bytes& bytes, Bytes const& chunk) { bytes.insert(bytes.end(), chunk.begin(), chunk.end()); };
  auto makeRoot = [&](bool preview, bool changedColor) {
    Bytes root(sizeof(MapChunkHeader)), colors(580);
    for (unsigned i = 3; i < colors.size(); i += 4)
      colors[i] = preview ? 0 : 187;
    if (changedColor) colors[4] = 92;
    append(root, make_chunk(fourcc('M','C','V','T'), Bytes(580)));
    append(root, make_chunk(fourcc('M','C','C','V'), colors));
    append(root, make_chunk(fourcc('M','C','N','R'), preview ? Bytes(435, 1) : Bytes(448, 7)));
    if (preview) root.resize(root.size() + 13, 0); // legacy MCNR padding is outside its size
    append(root, make_chunk(fourcc('M','C','S','E'), {}));
    if (preview) return root;
    auto const offset = static_cast<std::uint32_t>(root.size());
    std::memcpy(root.data() + 88, &offset, 4);
    auto result = finalizeRetailRootLayout(root);
    require(std::memcmp(result.data() + 88, &offset, 4) == 0, "Empty native MCSE pointer changed");
    return result;
  };
  auto const native = makeRoot(false, false);
  auto rewrite = [&](bool editedNormals, bool editedColor) {
    auto const live = makeRoot(true, editedColor);
    PredominantSlotChanges changes{};
    changes.preserveNormals = !editedNormals;
    auto const edit = ShadowEdit::Preserve;
    bool shadow = false;
    return rewrite_mcnk(native, {mcnk,0,0,static_cast<unsigned>(native.size())},
      live, {mcnk,0,0,static_cast<unsigned>(live.size())}, true, &edit, shadow, nullptr, &changes);
  };
  require(rewrite(false,false) == make_chunk(mcnk,native), "Preview changed native ROOT bytes");
  auto expected = makeRoot(false,true);
  require(rewrite(false,true) == make_chunk(mcnk,expected), "MCCV paint changed the native fourth channel");
  auto const parts = parse_chunks(expected, sizeof(MapChunkHeader), expected.size(), "expected ROOT");
  auto const* normals = find_chunk(parts, fourcc('M','C','N','R'));
  require(normals && normals->size == 448, "Missing test normals");
  std::fill_n(expected.begin() + normals->payload, 435, 1);
  std::fill_n(expected.begin() + normals->payload + 435, 13, 0);
  require(rewrite(true,true) == make_chunk(mcnk,expected), "Edited normals were lost");
  std::fill_n(expected.begin() + 88, 4, 0x7f);
  auto const rebuilt = finalizeRetailRootLayout(expected);
  require(std::all_of(rebuilt.begin()+88, rebuilt.begin()+92, [](auto b) { return !b; }),
          "Stale empty MCSE pointer retained");
}

void checkGrassCellSave(RetailObjectTransfer::Bytes const& mddf, RetailObjectTransfer::Bytes const& modf,
                        RetailObjectTransfer::Bytes const& obj1)
{
  using Bytes = RetailObjectTransfer::Bytes;
  using Noggit::Formats::ADT::PredominantMap;
  constexpr auto mcnk = fourcc('M','C','N','K'), mptx = fourcc('M','P','T','X');
  constexpr unsigned target = 6 * 16 + 9;
  auto append = [](Bytes& bytes, Bytes const& chunk) { bytes.insert(bytes.end(), chunk.begin(), chunk.end()); };
  auto const version = make_chunk(fourcc('M','V','E','R'), uint32_payload({18}));
  Bytes root = version, tex0 = version, obj0 = version, legacy = version;
  append(obj0, make_chunk(fourcc('M','D','D','F'), mddf));
  append(obj0, make_chunk(fourcc('M','O','D','F'), modf));
  append(obj0, make_chunk(fourcc('M','C','X','X'), {8,4,1}));
  RetailObjectTransfer::ModelSources models;
  auto const wmos = RetailObjectTransfer::readWmoSources(obj0, obj1, true, &models);

  // The chosen slot must already exist. Preserve every authored effect and
  // compressed MCAL byte even though the working copy uses decoded alpha.
  std::vector<std::uint32_t> const ids{101,102,103,104,105,106,107,108};
  append(tex0, make_chunk(fourcc('M','D','I','D'), uint32_payload(ids)));
  TexturePaletteRemap palette{ids, ids, true};
  auto texture = [&](bool compressed) {
    std::vector<ENTRY_MCLY> layers(ids.size());
    Bytes alpha;
    for (unsigned i = 0; i < layers.size(); ++i)
    {
      layers[i].textureID = i;
      layers[i].effectID = 196510 + i;
      if (!i) continue;
      layers[i].flags = FLAG_USE_ALPHA | (compressed ? FLAG_ALPHA_COMPRESSED : 0);
      layers[i].ofsAlpha = static_cast<unsigned>(alpha.size());
      if (compressed)
        for (unsigned n = 0; n < 4096; n += 64)
          alpha.insert(alpha.end(), {0xc0, static_cast<std::uint8_t>(i)});
      else
        alpha.insert(alpha.end(), 4096, static_cast<std::uint8_t>(i));
    }
    auto chunks = make_chunk(fourcc('M','C','L','Y'), record_bytes(layers));
    append(chunks, make_chunk(fourcc('M','C','A','L'), alpha));
    return chunks;
  };
  auto const native = make_chunk(mcnk, texture(true)), working = texture(false);
  for (unsigned i = 0; i < 256; ++i)
  {
    MapChunkHeader h{};
    h.ix = i % 16;
    h.iy = i / 16;
    h.doodadStencil[4] = 0x15;
    h.doodadMapping[4] = 0x5e4b;
    Bytes chunk(sizeof(h));
    std::memcpy(chunk.data(), &h, sizeof(h));
    auto live = chunk;
    append(live, working);
    append(legacy, make_chunk(mcnk, live));
    append(tex0, native);
    append(chunk, make_chunk(fourcc('M','C','V','T'), Bytes(580)));
    append(chunk, make_chunk(fourcc('M','C','N','R'), Bytes(448)));
    append(chunk, make_chunk(mptx, Bytes(16, 0x15)));
    append(chunk, make_chunk(fourcc('M','C','X','X'), {static_cast<std::uint8_t>(i)}));
    append(root, make_chunk(mcnk, finalizeRetailRootLayout(chunk)));
  }
  auto const liveAt = parse_chunks(legacy, "working tile").at(target + 1).payload;
  auto const source = parse_chunks(root, "native ROOT").at(target + 1);
  auto const subs = parse_chunks(root, source.payload + sizeof(MapChunkHeader), source.payload + source.size, "grass");
  auto const* plane = find_chunk(subs, mptx);
  require(plane && plane->size == 16, "Missing source MPTX in the grass fixture");
  auto const highAt = plane->payload;
  auto const original = root;
  auto expected = root;
  PredominantMap map;
  std::memcpy(map.base.data(), root.data() + source.payload + 64, 16);
  require(map.load(true, 1, std::span(root).subspan(highAt, 16)) && map.at(7,4) == 1,
          "Unexpected native grass slot at the row boundary");
  auto save = [&] {
    std::array<PredominantSlotChanges, 256> changes{};
    RetailShadowEdits shadows{};
    std::array<bool, 256> texShadows{};
    require(rewrite_mcnks(tex0, legacy, false, &shadows, texShadows, &palette, &changes) == tex0,
            "Grass edit changed TEX0 material, effect ID or alpha bytes");
    require(std::ranges::all_of(changes, &PredominantSlotChanges::layersPreserved),
            "Grass stroke must preserve all 256 native layer tables.");
    changes[target].supported = true;
    changes[target].liveFactors = map.factors;
    root = rewrite_mcnks(root, legacy, true, &shadows, texShadows, nullptr, &changes);
    require(root == expected, "Grass edit changed a neighboring cell, chunk or unrelated ROOT byte");
    bool changed = false;
    require(primary_for_save(obj0, mddf, modf, wmos, true, &changed, &models) == obj0 && !changed,
            "Grass edit changed the OBJ0 placement table");
    require(obj1_for_save(obj0, obj1, mddf, modf, &wmos, changed, &models) == obj1,
            "Grass edit changed OBJ1 LOD data");
    std::memcpy(map.base.data(), root.data() + source.payload + 64, 16);
    require(map.load(true, 1, std::span(root).subspan(highAt, 16)), "Cannot reload grass factors");
  };
  // The expected bytes are independent of PredominantMap's packing logic.
  legacy[liveAt + 84] = expected[source.payload + 84] = 0x95; // row 4, bit 7
  save();
  map.set(7, 4, 6);
  std::memcpy(legacy.data() + liveAt + 64, map.base.data(), 16);
  expected[source.payload + 73] = 0x9e;
  expected[highAt + 9] = 0x55;
  save();
  require(map.at(7,4) == 6 && (root[source.payload + 84] & 0x80), "Layer choice cleared the grass ban");
  save();
  legacy[liveAt + 84] = expected[source.payload + 84] = 0x15;
  save();
  require(map.at(7,4) == 6, "Explicit grass restore discarded the chosen slot");
  map.set(7, 4, 1);
  std::memcpy(legacy.data() + liveAt + 64, map.base.data(), 16);
  expected = original;
  save();
}

void checkLegacyModelSave(RetailObjectTransfer::Bytes const& obj1, ENTRY_MDDF native)
{
  using namespace RetailObjectTransfer;
  auto old = native;
  old.uniqueID=8001; old.flags=0x04;
  auto nearOnly = native;
  nearOnly.uniqueID=8002;
  auto primaryTag=fourcc('M','D','D','F');
  auto obj0=make_chunk(primaryTag,record_bytes(std::vector<ENTRY_MDDF>{native,old,nearOnly}));
  ModelSources provenance;
  auto wmos=readWmoSources(obj0,obj1,true,&provenance);
  auto edited = std::vector<ENTRY_MDDF>{native,old,nearOnly};
  for(auto& entry : edited) { entry.nameID=0; entry.flags=0; }
  auto work=make_chunk(primaryTag,record_bytes(edited));
  std::string name=std::to_string(native.nameID);
  Bytes asset(name.begin(),name.end());
  asset.push_back(0);
  for(auto const& part : {make_chunk(fourcc('M','M','D','X'),asset),make_chunk(fourcc('M','M','I','D'),record_bytes(std::vector<std::uint32_t>{0}))})
    work.insert(work.end(),part.begin(),part.end());
  auto mddf=modern_placements<ENTRY_MDDF>(work,primaryTag,fourcc('M','M','I','D'),fourcc('M','M','D','X'),obj0,&provenance);
  old.flags|=0x40;
  require(mddf==record_bytes(std::vector<ENTRY_MDDF>{native,old,nearOnly}),"Normal save lost legacy flags on FileDataID conversion");
  auto extent=[](auto const&){ return std::array<float,7>{0,0,0,1,0,0,1}; };
  auto savedObj0=primary_for_save(obj0,mddf,{},wmos,true,nullptr,&provenance);
  ModelLodSaveContext local;
  auto savedObj1=obj1_for_save(obj0,obj1,mddf,{},&wmos,false,&provenance,extent,&local);
  ModelSources reloaded;
  readWmoSources(savedObj0,savedObj1,true,&reloaded);
  require(reloaded.at(old.uniqueID).lod.has_value() && local.warnings.empty(),
          "Normal save did not restore a proven legacy FileDataID placement");
  require(!reloaded.at(nearOnly.uniqueID).lod,"Legacy repair promoted an intentional near-only UID of the same FileDataID");
  require(reloaded.at(old.uniqueID).lod->byte==provenance.at(native.uniqueID).lod->byte &&
          reloaded.at(old.uniqueID).lod->levels==provenance.at(native.uniqueID).lod->levels,
          "Legacy repair lost native model metadata");
  require(primary_for_save(savedObj0,mddf,{},wmos,true,nullptr,&reloaded)==savedObj0 &&
          obj1_for_save(savedObj0,savedObj1,mddf,{},&wmos,false,&reloaded,extent)==savedObj1,
          "Reopening an ordinarily repaired legacy placement changed the OBJ pair");
  auto indexed=obj0;
  auto offsets=record_bytes(std::vector<std::uint32_t>(native.nameID+1,0));
  for(auto const& part : {make_chunk(fourcc('M','M','D','X'),asset),make_chunk(fourcc('M','M','I','D'),offsets)})
    indexed.insert(indexed.end(),part.begin(),part.end());
  auto indexedLod=obj1_for_save(indexed,obj1,mddf,{},&wmos,false,&provenance,extent,&local);
  ModelSources indexedRows;
  readWmoSources(savedObj0,indexedLod,true,&indexedRows);
  require(!indexedRows.at(old.uniqueID).lod,"A filename index was mistaken for an unflagged direct FileDataID");
}

void checkCrossTileModelSave(RetailObjectTransfer::Bytes const& sourceObj1,
                             RetailObjectTransfer::Bytes const& targetObj1, ENTRY_MDDF model)
{
  using namespace RetailObjectTransfer;
  auto primary = [](std::vector<ENTRY_MDDF> const& models) {
    return make_chunk(fourcc('M','D','D','F'),record_bytes(models));
  };
  auto extent = [](Bytes const& record) {
    auto bounds = Noggit::Formats::ADT::transformModelBounds({{-1,-2,-3},{4,5,6}},record);
    return RetailObjectTransfer::extent({bounds.min.x,bounds.min.y,bounds.min.z,bounds.max.x,bounds.max.y,bounds.max.z});
  };
  model.flags |= 1; // The native OBJ1 in this fixture has a different low flag.
  auto sourcePrimary = primary({model});
  ModelSources provenance;
  auto wmos = readWmoSources(sourcePrimary,sourceObj1,true,&provenance);
  auto const& source = provenance.at(model.uniqueID);
  require(source.lod.has_value(),"Cross-tile fixture has no native M2 LOD");
  auto moved = model;
  moved.pos[0] += 550.f; moved.rot[1] = 90.f; moved.scale = 1448;
  auto pasted = moved;
  pasted.uniqueID = 0xf1234567u; pasted.pos[2] += 8.f;
  provenance.emplace(pasted.uniqueID,source);
  auto removedPrimary = primary_for_save(sourcePrimary,{},{},wmos,true,nullptr,&provenance);
  auto removedLod = obj1_for_save(sourcePrimary,sourceObj1,{},{},&wmos,false,&provenance,extent);
  ModelSources removed;
  readWmoSources(removedPrimary,removedLod,true,&removed);
  require(removed.empty(),"Moving a model left its placement in the source OBJ0");
  for(auto const& [offset, row] : read(removedLod,true))
    require(row.wmo || RetailObjectTables::word(row.record,4)!=model.uniqueID,
            "Moving a model left its LOD in the source OBJ1");

  auto payload = record_bytes(std::vector<ENTRY_MDDF>{moved,pasted});
  auto destPrimary = primary_for_save(primary({}),payload,{},wmos,true,nullptr,&provenance);
  auto destLod = obj1_for_save(primary({}),targetObj1,payload,{},&wmos,false,&provenance,extent);
  ModelSources saved;
  readWmoSources(destPrimary,destLod,true,&saved);
  require(saved.size()==2,"Cross-tile move/copy created unexpected primary records");
  for(auto const& expected : {moved,pasted}) {
    auto const& entry = saved.at(expected.uniqueID);
    auto const expectedRecord = record_bytes(std::vector<ENTRY_MDDF>{expected});
    require(entry.primary.record==expectedRecord && entry.lod &&
            std::equal(expectedRecord.begin(),expectedRecord.begin()+34,entry.lod->record.begin()),
            "Cross-tile save lost the moved or copied transform/UID");
    require(entry.lod->levels==source.lod->levels && entry.lod->byte==source.lod->byte &&
            entry.lod->definition==source.lod->definition && entry.lod->lod==source.lod->lod &&
            entry.lod->record[34]==source.lod->record[34] && entry.lod->record[35]==source.lod->record[35],
            "Cross-tile save lost M2 LOD flags, membership or optional metadata");
  }
  auto const chunks = RetailObjectTables::chunks(destLod);
  for(auto const& [offset,row] : read(destLod,true))
    if(!row.wmo && saved.contains(RetailObjectTables::word(row.record,4)))
      require(stored_model_extent(destLod,chunks,offset)==extent(row.record),
              "Cross-tile move/copy failed to recalculate MLDX for the new transform");
  require(primary_for_save(destPrimary,payload,{},wmos,true,nullptr,&saved)==destPrimary &&
          obj1_for_save(destPrimary,destLod,payload,{},&wmos,false,&saved,extent)==destLod,
          "Reopening and saving a cross-tile move or copy changed the resulting OBJ pair");
}

void checkOrdinaryDonorSave(RetailObjectTransfer::Bytes const& donor,
                            RetailObjectTransfer::Bytes const& destination, ENTRY_MDDF placement)
{
  using namespace RetailObjectTransfer;
  placement.uniqueID = 0xe0000012u;
  auto const payload = record_bytes(std::vector<ENTRY_MDDF>{placement});
  auto const init = make_chunk(fourcc('M','D','D','F'),{});
  auto const near = primary_for_save(init,payload,{},{},true);
  auto extent = [](Bytes const&) { return std::array<float,7>{0,0,0,1,0,0,1}; };
  auto save = [&](ModelLodSaveContext& context) {
    return obj1_for_save(init,destination,payload,{},nullptr,false,nullptr,extent,&context);
  };
  auto savedModel = [&](Bytes const& obj1) {
    ModelSources models;
    readWmoSources(near,obj1,true,&models);
    return models.at(placement.uniqueID);
  };
  ModelLodSaveContext matching;
  unsigned donorReads = 0;
  matching.loadDonors = [&] { ++donorReads; return std::vector<Bytes>{donor,donor}; };
  auto far = save(matching);
  auto assigned = savedModel(far);
  require(assigned.lod && assigned.lod->levels==4 && assigned.lod->byte==0x19 && matching.warnings.empty(),
          "Normal save failed to add a new FileDataID from matching same-map donor profiles");
  auto const readsAfterSave=donorReads;
  require(readsAfterSave && obj1_for_save(near,far,payload,{},nullptr,false,nullptr,extent,&matching)==far &&
          donorReads==readsAfterSave,"An unchanged saved donor placement was rescanned or rewritten");

  // Copy again in the same session using the source metadata read from the first save.
  auto pasted=placement;
  ++pasted.uniqueID; pasted.pos[2]+=20.f;
  auto pastedModels=record_bytes(std::vector<ENTRY_MDDF>{pasted});
  ModelSources justSaved{{pasted.uniqueID,assigned}};
  auto pastedNear=primary_for_save(init,pastedModels,{},{},true,nullptr,&justSaved);
  ModelLodSaveContext noDonor;
  auto pastedFar=obj1_for_save(init,destination,pastedModels,{},nullptr,false,&justSaved,extent,&noDonor);
  ModelSources copiedRows;
  readWmoSources(pastedNear,pastedFar,true,&copiedRows);
  auto const& pastedRow=copiedRows.at(pasted.uniqueID);
  require(pastedRow.lod && pastedRow.lod->byte==assigned.lod->byte && pastedRow.lod->levels==assigned.lod->levels &&
          std::equal(pastedModels.begin(),pastedModels.begin()+34,pastedRow.lod->record.begin()) && noDonor.warnings.empty(),
          "Copying a just-saved M2 lost the newly acquired LOD profile");

  auto copySource=assigned;
  copySource.lod.reset();
  auto origin=placement;
  origin.uniqueID=97531;
  copySource.primary.record=record_bytes(std::vector<ENTRY_MDDF>{origin});
  ModelSources knownNearOnly{{placement.uniqueID,copySource}};
  auto copied=obj1_for_save(init,destination,payload,{},nullptr,false,&knownNearOnly,extent,&matching);
  require(!savedModel(copied).lod && donorReads==readsAfterSave,
          "A known near-only source copy was promoted using a donor");

  auto conflict=donor;
  auto const table=RetailObjectTables::chunks(conflict);
  conflict[table.at("BDLM").offset]^=1;
  auto badBounds=donor;
  RetailObjectTransfer::store(badBounds,table.at("XDLM").offset+24,999.f);
  for(auto const& candidates : {std::vector<Bytes>{},std::vector<Bytes>{donor,conflict},
                                std::vector<Bytes>{conflict,donor},std::vector<Bytes>{badBounds}}) {
    ModelLodSaveContext unresolved;
    unresolved.loadDonors = [&] { return candidates; };
    auto const unresolvedObj1=save(unresolved);
    require(!savedModel(unresolvedObj1).lod,"A missing or conflicting donor produced an invented OBJ1 record");
    require(unresolvedObj1==destination,"Near-only save reordered existing OBJ1 placements or auxiliary tables");
    require(std::any_of(unresolved.warnings.begin(),unresolved.warnings.end(),[&](std::string const& warning) {
      return warning.find(std::to_string(placement.nameID))!=std::string::npos &&
             warning.find(std::to_string(placement.uniqueID))!=std::string::npos;
    }),"Missing or conflicting donor evidence lacked the affected UID and FileDataID in its diagnostic");
  }
}

int main(int argc, char** argv)
{
  try {
    checkSplitShadowWrites();
    checkRetailRootEdits();
    checkExtendedTerrainLayers();
    checkMidnightPredominantRemap();
    // Normalizing angles next to +/-180 degrees must not cross the boundary twice.
    for (auto angle : {std::nextafter(180.f, 0.f), std::nextafter(-180.f, -181.f), 180.f, -180.f}) {
      ENTRY_MDDF before{};
      before.uniqueID = 42;
      before.nameID = 123;
      before.scale = 1024;
      before.rot[2] = angle;
      auto after = before;
      after.rot[2] = angle - std::floor((angle + 180.f) / 360.f) * 360.f;
      auto original = make_chunk(fourcc('M','D','D','F'), record_bytes(std::vector<ENTRY_MDDF>{before}));
      require(same_placements<ENTRY_MDDF>(original, record_bytes(std::vector<ENTRY_MDDF>{after}), fourcc('M','D','D','F')),
              "One-step normalization near 180 degrees changed a placement");
      after.rot[2] += 0.01f;
      require(!same_placements<ENTRY_MDDF>(original, record_bytes(std::vector<ENTRY_MDDF>{after}), fourcc('M','D','D','F')),
              "Real small rotation change was ignored");
    }
    std::cout << "PASS rotation boundary normalization; actual 0.01-degree edits remain detectable\n";
    {
      ENTRY_MDDF a{}, b{};
      a.nameID=101; a.uniqueID=1; a.scale=1024; a.flags=0x40;
      b=a; b.nameID=102; b.uniqueID=2;
      LodMapObject wa{}, wb{};
      wa.nameID=201; wa.uniqueID=3; wa.flags=0x0e; wa.scale=1024;
      wb=wa; wb.nameID=202; wb.uniqueID=4;
      LodExtent small{}, large{};
      small.max[0]=small.radius=1; large.max[0]=large.radius=10;
      std::vector<std::uint8_t> original;
      auto add=[&](std::uint32_t tag, auto data) {
        auto c=make_chunk(tag,data); original.insert(original.end(),c.begin(),c.end());
      };
      add(fourcc('M','L','D','D'),record_bytes(std::vector<ENTRY_MDDF>{a,b}));
      add(fourcc('M','L','D','X'),record_bytes(std::vector<LodExtent>{small,large}));
      add(fourcc('M','L','D','B'),std::vector<std::uint8_t>{0x19,0x40});
      add(fourcc('M','L','M','D'),record_bytes(std::vector<LodMapObject>{wa,wb}));
      add(fourcc('M','L','M','X'),record_bytes(std::vector<LodExtent>{small,large}));
      add(fourcc('M','L','M','B'),std::vector<std::uint8_t>{0x26,0x80});
      std::vector<std::uint32_t> levels(12);
      levels[5]=levels[11]=2;
      add(fourcc('M','L','F','D'),record_bytes(levels));
      std::vector<ENTRY_MODF> objects(2);
      for(std::size_t i=0;i<2;++i)
      {
        auto const& source=i?wb:wa;
        std::memcpy(&objects[i],&source,32);
        objects[i].flags=0x0c; objects[i].scale=1024;
      }
      auto output=rewrite_obj1(original,record_bytes(std::vector<ENTRY_MDDF>{a,b}),record_bytes(objects));
      checkGrassCellSave(record_bytes(std::vector<ENTRY_MDDF>{a,b}), record_bytes(objects), output);
      auto c=parse_chunks(output,"regression");
      auto values=[&](std::uint32_t tag) {
        auto p=find_chunk(c,tag);
        return std::vector<std::uint8_t>(output.begin()+p->payload,output.begin()+p->payload+p->size);
      };
      require(values(fourcc('M','L','D','B'))==std::vector<std::uint8_t>({0x40,0x19}),"Sorted MLDB did not follow its models");
      require(values(fourcc('M','L','M','B'))==std::vector<std::uint8_t>({0x80,0x26}),"Sorted MLMB did not follow its WMOs");
      auto saved=placement_records<LodMapObject>(output,*find_chunk(c,fourcc('M','L','M','D')),"saved");
      require(saved[0].flags==0x0e && saved[1].flags==0x0e,"OBJ0 flags overwrote WMO LOD flags");
      require(rewrite_obj1(output,record_bytes(std::vector<ENTRY_MDDF>{a,b}),record_bytes(objects))==output,"Repeated third-LOD save changed bytes");
      // OBJ0 and OBJ1 may use different MWDS selectors for the same UID.
      auto mwdsOriginal=original;
      wa.flags=0x8e;wa.doodadSet=0;
      mwdsOriginal=replace_top_level_chunk(mwdsOriginal,fourcc('M','L','M','D'),
        make_chunk(fourcc('M','L','M','D'),record_bytes(std::vector<LodMapObject>{wa,wb})));
      auto mwds=make_chunk(fourcc('M','W','D','S'),record_bytes(std::vector<std::uint16_t>{1,2}));
      mwdsOriginal.insert(mwdsOriginal.end(),mwds.begin(),mwds.end());
      auto mwdr=make_chunk(fourcc('M','W','D','R'),record_bytes(std::vector<std::uint32_t>{0,1}));
      mwdsOriginal.insert(mwdsOriginal.end(),mwdr.begin(),mwdr.end());
      auto primary=objects;primary[0].flags=0x8c;primary[0].doodadSet=1;
      auto retained=rewrite_obj1(mwdsOriginal,record_bytes(std::vector<ENTRY_MDDF>{a,b}),record_bytes(primary));
      auto rc=parse_chunks(retained,"MWDS regression");
      auto rw=placement_records<LodMapObject>(retained,*find_chunk(rc,fourcc('M','L','M','D')),"MLMD");
      auto instance=std::find_if(rw.begin(),rw.end(),[](auto const& x){return x.uniqueID==3;});
      require(instance!=rw.end() && instance->doodadSet==0 && instance->flags==0x8e,
        "OBJ0 MWDS selector overwrote an OBJ1-local reference");
      require(rewrite_obj1(retained,record_bytes(std::vector<ENTRY_MDDF>{a,b}),record_bytes(primary))==retained,
        "Repeated MWDS save changed bytes");
      RetailObjectTransfer::WmoSource wmoSource;
      wmoSource.primary.wmo=true;
      wmoSource.primary.record=record_bytes(std::vector<ENTRY_MODF>{primary[0]});
      wmoSource.primary.sets={1,2};wmoSource.lodKnown=true;
      for(auto const& [at,data]:RetailObjectTransfer::read(mwdsOriginal,true))
        if(data.wmo && RetailObjectTables::word(data.record,4)==3)wmoSource.lod=data;
      RetailObjectTransfer::WmoSources runtimeSources{{3,wmoSource},{999,wmoSource}};
      auto pasted=primary;
      auto pastedObject=primary[0];pastedObject.uniqueID=999;pastedObject.pos[0]+=10;
      pasted.push_back(pastedObject);
      auto pastedLod=rewrite_obj1(mwdsOriginal,record_bytes(std::vector<ENTRY_MDDF>{a,b}),record_bytes(pasted),nullptr,{},&runtimeSources);
      bool foundCopy=false;
      for(auto const& [at,data]:RetailObjectTransfer::read(pastedLod,true))
        if(data.wmo && RetailObjectTables::word(data.record,4)==999)
        {
          foundCopy=true;
          require(data.sets==std::vector<std::uint16_t>({1,2}) && data.byte==0x26 && data.levels==4,
            "Pasted WMO lost semantic sets, opaque data or LOD membership");
          require((RetailObjectTables::word(data.record,32)&0xffff)==0x8e,
            "Pasted WMO copied primary flags over LOD flags");
        }
      require(foundCopy,"Pasted WMO LOD placement was omitted");
      auto newM2=a;newM2.uniqueID=123456;
      auto mixedSaved=rewrite_obj1(mwdsOriginal,record_bytes(std::vector<ENTRY_MDDF>{a,b,newM2}),record_bytes(pasted),nullptr,{},&runtimeSources);
      require(mixedSaved==pastedLod,"New primary-only M2 changed existing M2/WMO LOD metadata");
      auto const modelBounds = [&](auto const&) {return std::array<float,7>{0,0,0,1,0,0,1};};
      auto const firstNear = make_chunk(fourcc('M','D','D','F'), record_bytes(std::vector<ENTRY_MDDF>{a,b}));
      auto const newNear = record_bytes(std::vector<ENTRY_MDDF>{a,b,newM2});
      auto withModels = obj1_for_save(firstNear, original, newNear, record_bytes(objects), &runtimeSources, false, nullptr, modelBounds);
      auto checkModelCopy = [&](auto const& file) {
        for(auto const& [at,row] : RetailObjectTransfer::read(file,true))
          if(!row.wmo && RetailObjectTables::word(row.record,4)==newM2.uniqueID)
            return row.levels==4 && row.byte==0x19 && RetailObjectTables::word(row.record,0)==a.nameID;
        return false;
      };
      require(checkModelCopy(withModels),"New M2 lost its exemplar's native LOD membership or optional data");
      auto primaryModels = make_chunk(fourcc('M','D','D','F'),newNear);
      auto repairedModels = original;
      require(restore_model_lod(primaryModels,repairedModels,a.nameID,modelBounds)==1 && checkModelCopy(repairedModels),
              "Explicit repair did not restore the requested existing primary-only model");
      auto repairedOnce = repairedModels;
      require(!restore_model_lod(primaryModels,repairedModels,a.nameID,modelBounds) && repairedOnce == repairedModels,
              "Repeated M2 LOD repair changed bytes");
      auto donor = make_chunk(fourcc('M','V','E','R'),record_bytes(std::vector<std::uint32_t>{18}));
      donor.insert(donor.end(),original.begin(),original.end());
      checkLegacyModelSave(donor,a);
      auto unrelated=a;
      unrelated.nameID=999;
      auto const modelTag=fourcc('M','L','D','D');
      auto const withoutModel=replace_top_level_chunk(donor,modelTag,
          make_chunk(modelTag,record_bytes(std::vector<ENTRY_MDDF>{unrelated,b})));
      checkOrdinaryDonorSave(donor,withoutModel,a);
      auto neighbor=unrelated;
      neighbor.uniqueID=901;
      auto moveTarget=replace_top_level_chunk(donor,modelTag,make_chunk(modelTag,record_bytes(std::vector<ENTRY_MDDF>{neighbor,b})));
      checkCrossTileModelSave(donor,moveTarget,a);
      auto emptyLod=empty_retail_obj1();
      auto emptyTables=RetailObjectTables::chunks(emptyLod);
      RetailObjectTables::validate(emptyLod,true);
      require(emptyTables.size()==6 && RetailObjectTables::word(emptyLod,emptyTables.at("REVM").offset)==18 &&
              emptyTables.at("DDLM").size==0 && emptyTables.at("XDLM").size==0 &&
              emptyTables.at("DMLM").size==0 && emptyTables.at("XMLM").size==0 &&
              emptyTables.at("DFLM").size==48,"New OBJ1 is missing native v18 placement or LOD tables");
      require(obj1_for_save({},emptyLod,{},{})==emptyLod,"Saving an empty tile created object LOD data");
      checkCrossTileModelSave(donor,emptyLod,a);
      auto donorWithoutMldb=replace_top_level_chunk(donor,fourcc('M','L','D','B'),{});
      ModelLodSaveContext newResource;
      newResource.loadDonors=[&] { return std::vector<RetailObjectTransfer::Bytes>{donorWithoutMldb}; };
      auto firstModels=record_bytes(std::vector<ENTRY_MDDF>{newM2});
      auto firstLod=obj1_for_save({},emptyLod,firstModels,{},nullptr,false,nullptr,modelBounds,&newResource);
      require(newResource.warnings.empty() && RetailObjectTables::count(RetailObjectTables::chunks(firstLod),"DDLM",36)==1,
              "An eligible model failed to create the first placement in a new OBJ1");
      ModelLodSaveContext noEvidence;
      require(obj1_for_save({},emptyLod,firstModels,{},nullptr,false,nullptr,modelBounds,&noEvidence)==emptyLod &&
              !noEvidence.warnings.empty(),"Unresolved new model triggered a needless OBJ1 allocation");
      auto const primaryOne=make_chunk(fourcc('M','D','D','F'),record_bytes(std::vector<ENTRY_MDDF>{newM2}));
      auto destination=withoutModel;
      bool usedDonor=false;
      require(restore_model_lod(primaryOne,destination,a.nameID,modelBounds,&donor,&usedDonor)==1 &&
              usedDonor && checkModelCopy(destination),"No M2 LOD repair using a compatible external profile");
      auto savedDonorRepair=destination;
      std::vector<std::uint8_t> junkDonor;
      require(!restore_model_lod(primaryOne,destination,a.nameID,modelBounds,&junkDonor,&usedDonor) &&
              !usedDonor && destination==savedDonorRepair,"Repair ignored a valid local OBJ1 example");
      auto rejectsDonor=[&](auto target,auto const& candidate) {
        auto before=target;
        try { restore_model_lod(primaryOne,target,a.nameID,modelBounds,&candidate); }
        catch(std::runtime_error const&) { return target==before; }
        return false;
      };
      auto conflict=b; conflict.nameID=a.nameID;
      auto ambiguous=replace_top_level_chunk(donor,modelTag,
        make_chunk(modelTag,record_bytes(std::vector<ENTRY_MDDF>{a,conflict})));
      require(rejectsDonor(ambiguous,donor),"Donor masked conflicting native metadata in the destination");
      require(rejectsDonor(withoutModel,ambiguous),"Ambiguous donor was accepted");
      auto badBounds=donor;
      auto extentTag=RetailObjectTables::chunks(donor).at("XDLM");
      float wrongRadius=7.f;
      std::memcpy(badBounds.data()+extentTag.offset+24,&wrongRadius,sizeof(float));
      require(rejectsDonor(withoutModel,badBounds),"Donor MLDX inconsistent with the asset was accepted");
      require(rejectsDonor(withoutModel,replace_top_level_chunk(donor,fourcc('M','L','D','B'),{})),
              "Different optional model tables were accepted");
      auto otherLevels=levels; otherLevels[3]=2; otherLevels[5]=0;
      auto const levelTag=fourcc('M','L','F','D');
      require(rejectsDonor(replace_top_level_chunk(withoutModel,levelTag,make_chunk(levelTag,record_bytes(otherLevels))),donor),
              "Incompatible destination model level ranges were accepted");
      auto movedModel=a;
      movedModel.pos[0]=12; movedModel.rot[1]=24; movedModel.scale=1536; movedModel.flags=0x41;
      auto movedPrimary=make_chunk(fourcc('M','D','D','F'),record_bytes(std::vector<ENTRY_MDDF>{movedModel}));
      auto movedBounds=[](auto const& record) {
        ENTRY_MDDF model{};
        std::memcpy(&model,record.data(),sizeof(model));
        return std::array<float,7>{model.pos[0],0,0,model.pos[0]+1,0,0,1};
      };
      auto rejectsSync=[&](auto const& near,auto const& far,std::set<std::uint32_t> const& uids) {
        auto copy=far;
        try { restore_model_lod(near,copy,a.nameID,movedBounds,nullptr,nullptr,uids); }
        catch(std::runtime_error const&) { return copy==far; }
        return false;
      };
      require(rejectsSync(movedPrimary,original,{}) && rejectsSync(movedPrimary,original,{b.uniqueID}) &&
              rejectsSync(primaryModels,original,{newM2.uniqueID}) && rejectsSync(movedPrimary,withoutModel,{a.uniqueID}),
              "M2 sync accepted an unnamed divergence, irrelevant UID, missing row or conflicting identity");
      auto collision=b; collision.uniqueID=a.uniqueID;
      require(rejectsSync(make_chunk(fourcc('M','D','D','F'),record_bytes(std::vector<ENTRY_MDDF>{movedModel,collision})),
                          original,{a.uniqueID}),"M2 sync accepted an OBJ0 UID shared with a different model");
      auto synced=original;
      require(restore_model_lod(movedPrimary,synced,a.nameID,movedBounds,nullptr,nullptr,{a.uniqueID})==0,
              "M2 sync counted an existing row as added");
      bool sawSync=false;
      for(auto const& [at,row] : RetailObjectTransfer::read(synced,true))
        if(!row.wmo && RetailObjectTables::word(row.record,4)==a.uniqueID) {
          auto expected=movedModel; expected.flags=a.flags;
          require(row.record==record_bytes(std::vector<ENTRY_MDDF>{expected}) && row.byte==0x19 && row.levels==4 &&
                  stored_model_extent(synced,RetailObjectTables::chunks(synced),at)==movedBounds(row.record),
                  "M2 sync failed to retain native flags/metadata or to update the geometry");
          sawSync=true;
        }
      require(sawSync && rejectsSync(movedPrimary,synced,{a.uniqueID}),"M2 sync allowed an already matching UID");
      require(!checkModelCopy(obj1_for_save(primaryModels,original,newNear,{},&runtimeSources,false,nullptr,modelBounds)),
              "Unrelated saves forced existing primary-only models into LOD");
      auto const allModels = RetailObjectTransfer::read(original,true);
      RetailObjectTransfer::ModelSources incoming;
      for (auto const& [at,row] : allModels)
        if (!row.wmo && RetailObjectTables::word(row.record,0)==a.nameID)
          incoming.emplace(newM2.uniqueID,RetailObjectTransfer::PlacementSource{row,row,true});
      auto foreignLod = obj1_for_save({},original,newNear,record_bytes(objects),&runtimeSources,false,&incoming,modelBounds);
      require(checkModelCopy(foreignLod),"Transferred M2 lost source LOD metadata");
      incoming.at(newM2.uniqueID).lod.reset();
      require(!checkModelCopy(obj1_for_save({},original,newNear,record_bytes(objects),&runtimeSources,false,&incoming,modelBounds)),
              "Transferred primary-only M2 gained an unwanted LOD row");
      RetailObjectTables::validate(mixedSaved,true);
      require(rewrite_obj1(mixedSaved,record_bytes(std::vector<ENTRY_MDDF>{a,b,newM2}),record_bytes(pasted),nullptr,{},&runtimeSources)==mixedSaved,
        "Repeated save with new primary-only M2 changed OBJ1 bytes");
      require(rewrite_obj1(pastedLod,record_bytes(std::vector<ENTRY_MDDF>{a,b}),record_bytes(pasted),nullptr,{},&runtimeSources)==pastedLod,
        "Repeated pasted WMO save changed bytes");
      auto directSelection=primary;
      directSelection[0].flags=0x0c;directSelection[0].doodadSet=7;directSelection[0].nameSet=9;
      runtimeSources.at(3).primary.sets.clear();
      auto directLod=rewrite_obj1(mwdsOriginal,record_bytes(std::vector<ENTRY_MDDF>{a,b}),record_bytes(directSelection),nullptr,{},&runtimeSources);
      for(auto const& [at,data]:RetailObjectTransfer::read(directLod,true))
        if(data.wmo && RetailObjectTables::word(data.record,4)==3)
          require(data.sets.empty() && RetailObjectTables::word(data.record,32)==(7u<<16|0x0e)
            && (RetailObjectTables::word(data.record,36)&0xffff)==9,
            "Explicit doodad/name-set selection failed to reach OBJ1");
      // Saving after a cross-tile repair must accept mixed base/third-level M2s.
      std::vector<std::uint32_t> mixedLevels(12);
      mixedLevels[2]=1;mixedLevels[3]=1;mixedLevels[5]=1;
      mixedLevels[8]=1;mixedLevels[9]=1;mixedLevels[11]=1;
      auto mixed=replace_top_level_chunk(original,fourcc('M','L','F','D'),
        make_chunk(fourcc('M','L','F','D'),record_bytes(mixedLevels)));
      auto moved=a;moved.pos[0]+=10;
      auto savedMixed=rewrite_obj1(mixed,record_bytes(std::vector<ENTRY_MDDF>{moved,b}),record_bytes(objects));
      auto mixedRows=RetailObjectTransfer::read(savedMixed,true);
      for(auto const& [offset,row]:mixedRows)
      {
        auto uid=RetailObjectTables::word(row.record,4);
        require(row.levels==((uid==1||uid==3)?1:4),"Later save changed mixed LOD membership");
      }
      auto withPrimaryOnly=objects;
      auto only=objects.front();only.uniqueID=999;withPrimaryOnly.push_back(only);
      auto beforePrimary=make_chunk(fourcc('M','D','D','F'),record_bytes(std::vector<ENTRY_MDDF>{a,b}));
      auto beforeWmos=make_chunk(fourcc('M','O','D','F'),record_bytes(withPrimaryOnly));
      beforePrimary.insert(beforePrimary.end(),beforeWmos.begin(),beforeWmos.end());
      auto retainedAbsence=obj1_for_save(beforePrimary,mixed,
        record_bytes(std::vector<ENTRY_MDDF>{moved,b}),record_bytes(withPrimaryOnly));
      require(RetailObjectTables::count(RetailObjectTables::chunks(retainedAbsence),"DMLM",40)==2,
        "Later save synthesized an intentionally absent LOD WMO");
      auto newWmo = objects.front();
      newWmo.uniqueID = 1000;
      auto updatedWmos = withPrimaryOnly;
      updatedWmos.push_back(newWmo);
      RetailObjectTransfer::WmoSources const noTransferSources;
      auto const modelBytes = record_bytes(std::vector<ENTRY_MDDF>{a,b});
      auto const withNewWmo = obj1_for_save(beforePrimary, original, modelBytes,
        record_bytes(updatedWmos), &noTransferSources);
      auto const savedWmos = RetailObjectTransfer::read(withNewWmo, true);
      bool createdNewWmo = false;
      for (auto const& [at, data] : savedWmos)
      {
        if (!data.wmo) continue;
        auto const uid = RetailObjectTables::word(data.record, 4);
        require(uid != only.uniqueID, "New WMO save promoted an unrelated primary-only placement");
        if (uid == newWmo.uniqueID)
        {
          createdNewWmo = true;
          require(data.levels == 4 && RetailObjectTables::word(data.record, 32) == newWmo.flags,
            "New WMO did not inherit the tile's third-level layout and its primary flags");
        }
      }
      require(createdNewWmo, "New WMO was omitted from OBJ1");
      auto const originalChunks = parse_chunks(original, "original OBJ1");
      auto const savedChunks = parse_chunks(withNewWmo, "saved OBJ1");
      for (auto const tag : {fourcc('M','L','D','D'), fourcc('M','L','D','X'), fourcc('M','L','D','B')})
      {
        auto const before = find_chunk(originalChunks, tag);
        auto const after = find_chunk(savedChunks, tag);
        require(before && after && before->size == after->size
          && std::equal(original.begin() + before->payload, original.begin() + before->payload + before->size,
                        withNewWmo.begin() + after->payload), "New WMO save changed an unrelated M2 chunk");
      }
      auto editedPrimaryOnly = withPrimaryOnly;
      editedPrimaryOnly.back().pos[0] += 1.f;
      auto const recovered = obj1_for_save(beforePrimary, mixed, modelBytes,
        record_bytes(editedPrimaryOnly), &noTransferSources);
      auto const recoveredWmos = RetailObjectTransfer::read(recovered, true);
      auto const restored = std::find_if(recoveredWmos.begin(), recoveredWmos.end(), [&](auto const& pair) {
        return pair.second.wmo && RetailObjectTables::word(pair.second.record, 4) == only.uniqueID;
      });
      require(restored != recoveredWmos.end() && restored->second.levels == 1,
        "Intentional transform edit did not recover the missing base-range WMO placement");
      bool rejected=false;
      auto bad=replace_top_level_chunk(original,fourcc('M','L','M','B'),make_chunk(fourcc('M','L','M','B'),{0x26}));
      auto obj0=make_chunk(fourcc('M','D','D','F'),record_bytes(std::vector<ENTRY_MDDF>{a,b}));
      auto wmos=make_chunk(fourcc('M','O','D','F'),record_bytes(objects));
      obj0.insert(obj0.end(),wmos.begin(),wmos.end());
      auto refs=make_chunk(fourcc('M','C','R','D'),record_bytes(std::vector<std::uint32_t>{1,0}));
      auto wrefs=make_chunk(fourcc('M','C','R','W'),record_bytes(std::vector<std::uint32_t>{0,1}));
      refs.insert(refs.end(),wrefs.begin(),wrefs.end());
      auto mcnk=make_chunk(fourcc('M','C','N','K'),refs);
      obj0.insert(obj0.end(),mcnk.begin(),mcnk.end());
      auto reorderedObjects=objects;std::reverse(reorderedObjects.begin(),reorderedObjects.end());
      reorderedObjects[0].extents[0].x=123.f;reorderedObjects[1].rot[0]=360.f;
      auto reorderedA=a;reorderedA.rot[2]=360.f;
      auto unchangedPrimary=primary_for_save(obj0,record_bytes(std::vector<ENTRY_MDDF>{b,reorderedA}),record_bytes(reorderedObjects),{},true);
      require(unchangedPrimary==obj0,"Semantic no-op changed original record order, MCNK indices, bounds or normalized angles");
      require(obj1_for_save(obj0,original,record_bytes(std::vector<ENTRY_MDDF>{b,reorderedA}),record_bytes(reorderedObjects),nullptr,unchangedPrimary!=obj0)==original,
        "Semantic no-op rebuilt original OBJ1");
      try{obj1_for_save(obj0,bad,record_bytes(std::vector<ENTRY_MDDF>{a,b}),record_bytes(objects));}
      catch(std::runtime_error const&){rejected=true;}
      require(rejected,"Unchanged placement save accepted corrupted MLMB");
      std::cout<<"PASS Retail OBJ1 writer: third LOD, sorting, parallel bytes, WMO flags, repeated save, malformed unchanged input\n";
    }
    if (argc == 1) return 0;
    if ((argc == 7 && std::string(argv[1]) == "--restore-model-lod") ||
        ((argc == 7 || argc == 8) && std::string(argv[1]) == "--ordinary-model-save") ||
        (argc >= 7 && std::string(argv[1]) == "--restore-model-lod-from"))
    {
      using Bytes = RetailObjectTransfer::Bytes;
      auto read = [](char const* filename) {
        std::ifstream input(filename,std::ios::binary);
        require(input.good(),"Cannot read M2 LOD fixture");
        return Bytes(std::istreambuf_iterator<char>(input), {});
      };
      auto const obj0 = read(argv[2]), original = read(argv[3]), expected = read(argv[4]);
      auto const local = Noggit::Formats::ADT::readUidAssetBounds(read(argv[5]),false);
      auto extent = [&](Bytes const& record) {
        auto b = Noggit::Formats::ADT::transformModelBounds(local,record);
        return RetailObjectTransfer::extent({b.min.x,b.min.y,b.min.z,b.max.x,b.max.y,b.max.z});
      };
      auto const asset = static_cast<std::uint32_t>(std::stoul(argv[6]));
      auto actual = original;
      bool const crossTile=std::string(argv[1])=="--restore-model-lod-from";
      bool usedDonor=false;
      std::set<std::uint32_t> sync;
      if(crossTile)
        for(int i=7;i<argc;++i) sync.insert(static_cast<std::uint32_t>(std::stoul(argv[i])));
      unsigned added=0;
      if (std::string(argv[1])=="--ordinary-model-save") {
        auto const chunks=parse_chunks(obj0,"original OBJ0");
        auto nearModels=placement_records<ENTRY_MDDF>(obj0,*find_chunk(chunks,fourcc('M','D','D','F')),"MDDF");
        for(auto& model : nearModels)
          if(model.nameID==asset && !(model.flags&0x40)) { model.flags|=0x40; ++added; }
        require(added!=0,"Real legacy fixture contains no unflagged records of the chosen FileDataID");
        auto const nearBytes=record_bytes(nearModels);
        auto const wmoBytes=record_bytes(placement_records<ENTRY_MODF>(obj0,*find_chunk(chunks,fourcc('M','O','D','F')),"MODF"));
        RetailObjectTransfer::ModelSources provenance;
        auto sources=RetailObjectTransfer::readWmoSources(obj0,original,true,&provenance);
        auto newPrimary=primary_for_save(obj0,nearBytes,wmoBytes,sources,true,nullptr,&provenance);
        ModelLodSaveContext context;
        if(argc==8) context.loadDonors=[&] { return std::vector<Bytes>{read(argv[7])}; };
        actual=obj1_for_save(obj0,original,nearBytes,wmoBytes,&sources,false,&provenance,extent,&context);
        require(context.warnings.empty(),"Unexpected warning during ordinary save of verified local examples");
        RetailObjectTransfer::ModelSources after;
        auto reopened=RetailObjectTransfer::readWmoSources(newPrimary,actual,true,&after);
        require(primary_for_save(newPrimary,nearBytes,wmoBytes,reopened,true,nullptr,&after)==newPrimary &&
                obj1_for_save(newPrimary,actual,nearBytes,wmoBytes,&reopened,false,&after,extent)==actual,
                "Ordinary repair on a real tile changed on the second save");
      } else {
        added=restore_model_lod(obj0,actual,asset,extent,crossTile?&expected:nullptr,&usedDonor,sync);
        auto once=actual;
        require(added && !restore_model_lod(obj0,actual,asset,extent) && actual==once,"M2 repair was empty or not idempotent");
      }
      auto modelRows = [](Bytes const& file) {
        std::map<unsigned,std::pair<Bytes,std::array<float,7>>> out;
        auto table = RetailObjectTables::chunks(file);
        for (auto const& [at,row] : RetailObjectTransfer::read(file,true))
          if (!row.wmo) {
            auto& entry = out[RetailObjectTables::word(row.record,4)];
            entry.first=row.record;
            auto index=(at-table.at("DDLM").offset)/36;
            std::memcpy(entry.second.data(),file.data()+table.at("XDLM").offset+28*index,28);
          }
        return out;
      };
      auto rows=modelRows(actual);
      if(crossTile) {
        auto previous=modelRows(original);
        require(rows.size()==previous.size()+added,"Unexpected model-count delta in donor repair");
        for(auto const& [uid,row] : previous) {
          auto const& after=rows.at(uid);
          if(sync.contains(uid))
            require(std::equal(row.first.begin()+34,row.first.end(),after.first.begin()+34) && after.second==extent(after.first),
                    "M2 sync lost native flags or the recalculated bounds");
          else require(after==row,"Donor repair changed a preexisting M2 row");
        }
        for(auto const& [at,row] : RetailObjectTransfer::read(obj0,false))
          if(!row.wmo && RetailObjectTables::word(row.record,0)==asset) {
            auto const& got=rows.at(RetailObjectTables::word(row.record,4)).first;
            require(std::equal(row.record.begin(),row.record.begin()+34,got.begin()),"Donor repair lost the OBJ0 transform");
          }
        auto before=RetailObjectTables::chunks(original), after=RetailObjectTables::chunks(actual);
        require(before.size()==after.size(),"Donor repair changed the chunk set");
        for(auto const& [tag,c] : before)
          if(tag!="DDLM" && tag!="XDLM" && tag!="DFLM" && tag!="BDLM" && tag!="LDLM" && tag!="ILDM" && tag!="DLDM") {
            auto dest=after.at(tag);
            require(c.size==dest.size && std::equal(original.begin()+c.offset,original.begin()+c.offset+c.size,actual.begin()+dest.offset),
                    "Donor repair changed an unrelated or WMO table");
          }
        std::cout<<"PASS real M2 fixture: "<<added<<" added, "<<sync.size()<<" synced, "<<rows.size()<<" total, "
                 <<(usedDonor?"donor":"local")<<" profile, original rows, WMO bytes, transforms and repeat verified\n";
        return 0;
      }
      auto expectedRows=modelRows(expected);
      require(rows.size()==expectedRows.size(),"Real M2 fixture count differs from reference");
      for(auto const& [uid,row] : expectedRows) {
        auto const& got=rows.at(uid);
        require(row.first==got.first,"Repaired M2 record differs from reference");
        for(unsigned i=0;i<7;++i) require(std::abs(row.second[i]-got.second[i]) < 0.02f,"M2 bounds differ from reference");
      }
      auto table=RetailObjectTables::chunks(actual), ref=RetailObjectTables::chunks(expected);
      require(table.size()==ref.size(),"M2 restoration changed the chunk set");
      for(auto const& [tag,c] : table)
        if(tag!="DDLM" && tag!="XDLM") {
          auto const r=ref.at(tag);
          require(c.size==r.size && std::equal(actual.begin()+c.offset,actual.begin()+c.offset+c.size,expected.begin()+r.offset),
                  "M2 restoration changed auxiliary or WMO bytes");
        }
      std::cout<<"PASS real M2 LOD restore: "<<added<<" added, "<<rows.size()<<" total, reference bounds and repeat verified\n";
      return 0;
    }
    if (argc == 6 && std::string(argv[1]) == "--repair-wmo")
    {
      auto read = [](char const* path) {
        std::ifstream input(path, std::ios::binary);
        require(input.good(), "Retail fixture could not be opened");
        return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(input)), {});
      };
      auto const obj0 = read(argv[2]);
      auto const obj1 = read(argv[3]);
      auto const uid = std::stoul(argv[4]);
      auto const chunks = parse_chunks(obj0, "Retail OBJ0");
      auto const* md = find_chunk(chunks, fourcc('M','D','D','F'));
      auto const* mo = find_chunk(chunks, fourcc('M','O','D','F'));
      require(md && mo, "Retail fixture is missing placement chunks");
      auto const modelBytes = record_bytes(placement_records<ENTRY_MDDF>(obj0, *md, "MDDF"));
      auto const objects = placement_records<ENTRY_MODF>(obj0, *mo, "MODF");
      auto updatedObjects = objects;
      auto const placement = std::find_if(updatedObjects.begin(), updatedObjects.end(), [&](auto const& entry) {
        return entry.uniqueID == uid;
      });
      require(placement != updatedObjects.end(), "Requested UID is missing from OBJ0");
      auto const wmoBytes = record_bytes(objects);
      auto const sources = RetailObjectTransfer::readWmoSources(obj0, obj1, true);
      auto const source = sources.find(uid);
      require(source != sources.end() && !source->second.lod, "Requested UID already has an OBJ1 placement");
      // Exercise the normal save path with an intentional edit, then save at
      // the original transform against the updated in-memory tile.
      placement->pos[0] += 0.25f;
      placement->extents[0].x += 0.25f;
      placement->extents[1].x += 0.25f;
      auto const movedPrimary = primary_for_save(obj0, modelBytes, record_bytes(updatedObjects), sources, true);
      auto const movedObj1 = obj1_for_save(obj0, obj1, modelBytes, record_bytes(updatedObjects), &sources);
      auto const movedSources = RetailObjectTransfer::readWmoSources(movedPrimary, movedObj1, true);
      require(movedSources.at(uid).lod.has_value(), "Edit failed to restore the OBJ1 placement");
      auto const repaired = obj1_for_save(movedPrimary, movedObj1, modelBytes, wmoBytes, &movedSources);
      auto const reloaded = RetailObjectTransfer::readWmoSources(obj0, repaired, true);
      auto const lod = reloaded.at(uid).lod;
      require(lod.has_value() && std::equal(lod->record.begin(), lod->record.begin() + 32,
        reloaded.at(uid).primary.record.begin()), "Restored OBJ1 transform differs from OBJ0");
      require(obj1_for_save(obj0, repaired, modelBytes, wmoBytes, &reloaded) == repaired,
        "Re-saving the repaired tile changed OBJ1 bytes");
      std::ofstream output(argv[5], std::ios::binary);
      output.write(reinterpret_cast<char const*>(repaired.data()), repaired.size());
      require(output.good(), "Repaired fixture could not be written");
      std::cout << "PASS WMO save, reload and repeat for UID " << uid << '\n';
      return 0;
    }
    if (argc == 4 && (std::string(argv[1]) == "--preserve" || std::string(argv[1]) == "--check-pair")) {
      bool const check_pair=std::string(argv[1])=="--check-pair";
      auto read = [](char const* path) {
        std::ifstream input(path, std::ios::binary);
        require(input.good(), "Retail fixture could not be opened");
        return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(input)), {});
      };
      auto obj0 = read(argv[2]);
      auto obj1 = read(argv[3]);
      RetailObjectTables::validate(obj0,false);
      RetailObjectTables::validate(obj1,true);
      auto chunks = parse_chunks(obj0, "Retail OBJ0");
      auto doodads = placement_records<ENTRY_MDDF>(obj0, *find_chunk(chunks, fourcc('M','D','D','F')), "MDDF");
      auto objects = placement_records<ENTRY_MODF>(obj0, *find_chunk(chunks, fourcc('M','O','D','F')), "MODF");
      RetailObjectTransfer::ModelSources semanticModels;
      auto semanticSources=RetailObjectTransfer::readWmoSources(obj0,obj1,true,&semanticModels);
      auto reversedDoodads=doodads;std::reverse(reversedDoodads.begin(),reversedDoodads.end());
      auto reversedWmos=objects;std::reverse(reversedWmos.begin(),reversedWmos.end());
      for(auto& entry:reversedWmos) { entry.extents[0].x+=1.f;if(entry.flags&0x80)++entry.doodadSet; }
      require(primary_for_save(obj0,record_bytes(reversedDoodads),record_bytes(reversedWmos),semanticSources,true)==obj0,
        "Real-tile paint-only save changed placement order, bounds, local selectors or chunk references");
      std::vector<std::uint8_t> strings;
      std::vector<std::uint32_t> offsets;
      auto legacy_doodads = doodads;
      for (size_t i = 0; i < doodads.size(); ++i) {
        auto name = std::to_string(doodads[i].nameID);
        offsets.push_back(static_cast<std::uint32_t>(strings.size()));
        strings.insert(strings.end(), name.begin(), name.end());
        strings.push_back(0);
        legacy_doodads[i].nameID = static_cast<std::uint32_t>(i);
        legacy_doodads[i].flags = 0;
      }
      auto legacy = make_chunk(fourcc('M','D','D','F'), record_bytes(legacy_doodads));
      auto names = make_chunk(fourcc('M','M','D','X'), strings);
      legacy.insert(legacy.end(), names.begin(), names.end());
      auto indices = make_chunk(fourcc('M','M','I','D'), record_bytes(offsets));
      legacy.insert(legacy.end(), indices.begin(), indices.end());
      require(modern_placements<ENTRY_MDDF>(legacy, fourcc('M','D','D','F'),
              fourcc('M','M','I','D'), fourcc('M','M','D','X'), obj0) == record_bytes(doodads),
              "Retail serialization changed original M2 flags or placement data");
      auto rewritten = obj1_for_save(obj0,obj1,record_bytes(doodads),record_bytes(objects),
                                     &semanticSources,true,&semanticModels);
      RetailObjectTables::validate(rewritten, true);
      require(obj1_for_save(obj0, obj1, record_bytes(doodads), record_bytes(objects)) == obj1,
              "Painting changed original OBJ1 bytes");
      auto normalized_doodads = doodads;
      auto normalized_objects = objects;
      unsigned normalized_angles = 0;
      auto normalize = [&](auto& entries) {
        for (auto& entry : entries)
          for (auto& angle : entry.rot) {
            auto const normalized = angle - std::floor((angle + 180.f) / 360.f) * 360.f;
            if (angle != normalized) ++normalized_angles;
            angle = normalized;
          }
      };
      normalize(normalized_doodads);
      normalize(normalized_objects);
      if(!check_pair)require(normalized_angles > 0, "Fixture does not exercise editor angle normalization");
      require(obj1_for_save(obj0, obj1, record_bytes(normalized_doodads), record_bytes(normalized_objects)) == obj1,
              "Editor angle normalization forced a LOD rewrite while painting");
      std::cout << "PASS " << normalized_angles << " normalized editor angles preserve OBJ1\n";
      if(!normalized_doodads.empty())
      {
        normalized_doodads[0].rot[1] += 1.f;
        require(!same_placements<ENTRY_MDDF>(obj0, record_bytes(normalized_doodads), fourcc('M','D','D','F')),
                "Real M2 rotation change was ignored");
      }
      if(!normalized_objects.empty())
      {
        normalized_objects[0].rot[1] += 1.f;
        require(!same_placements<ENTRY_MODF>(obj0, record_bytes(normalized_objects), fourcc('M','O','D','F')),
                "Real WMO rotation change was ignored");
      }
      std::reverse(doodads.begin(), doodads.end());
      std::reverse(objects.begin(), objects.end());
      require(obj1_for_save(obj0, obj1, record_bytes(doodads), record_bytes(objects)) == obj1,
              "Placement serialization order changed original OBJ1 bytes");
      if(check_pair && objects.empty())return 0;
      require(!objects.empty(), "Expected a WMO fixture");
      objects[0].extents[0].x += 1;
      objects[0].extents[1].y += 2;
      require(obj1_for_save(obj0, obj1, record_bytes(doodads), record_bytes(objects)) == obj1,
              "Derived WMO bounds forced a LOD rewrite");
      auto resized_objects = objects;
      resized_objects[0].scale += 1;
      RetailObjectTables::validate(obj1_for_save(obj0, obj1, record_bytes(doodads), record_bytes(resized_objects),
                                                 &semanticSources,false,&semanticModels), true);
      if(check_pair && doodads.empty())return 0;
      require(!doodads.empty(), "Expected an M2 fixture");
      doodads[0].pos[0] += 10;
      RetailObjectTables::validate(obj1_for_save(obj0, obj1, record_bytes(doodads), record_bytes(objects),
                                                 &semanticSources,false,&semanticModels), true);
      std::cout << "PASS real Retail fixture: unchanged/reordered placements and derived WMO bounds preserve OBJ1; moved M2 and resized WMO retain valid auxiliary tables\n";
      return 0;
    }
    for (int fixture = 1; fixture < argc; ++fixture) {
      std::ifstream input(argv[fixture], std::ios::binary);
      require(input.good(), "Fixture could not be opened");
      std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
      auto chunks = parse_chunks(bytes, "fixture");
      auto doodads = placement_records<ENTRY_MDDF>(bytes, *find_chunk(chunks, fourcc('M','L','D','D')), "MLDD");
      auto lod_objects = placement_records<LodMapObject>(bytes, *find_chunk(chunks, fourcc('M','L','M','D')), "MLMD");
      auto extents = placement_records<LodExtent>(bytes, *find_chunk(chunks, fourcc('M','L','M','X')), "MLMX");
      std::vector<ENTRY_MODF> objects;
      for (std::size_t i = 0; i < lod_objects.size(); ++i) {
        ENTRY_MODF object{};
        std::memcpy(&object, &lod_objects[i], 32);
        std::memcpy(reinterpret_cast<std::uint8_t*>(&object) + 56,
                    reinterpret_cast<std::uint8_t const*>(&lod_objects[i]) + 32, 8);
        object.extents[0] = {17066.666f - extents[i].max[1], extents[i].min[2], 17066.666f - extents[i].max[0]};
        object.extents[1] = {17066.666f - extents[i].min[1], extents[i].max[2], 17066.666f - extents[i].min[0]};
        objects.push_back(object);
      }
      bool had_lod = find_chunk(chunks, fourcc('M','L','D','L')) != nullptr;
      bool had_groups = find_chunk(chunks, fourcc('M','L','F','D')) != nullptr;
      for (int scenario = 0; scenario < 4; ++scenario) {
        auto edited = doodads;
        auto edited_objects = objects;
        if (scenario == 1) {
          if (!edited.empty()) edited.at(0).pos[0] += 10;
          if (!edited_objects.empty()) edited_objects.at(0).pos[0] += 10;
        } else if (scenario == 2) {
          auto added = edited.empty() ? ENTRY_MDDF{} : edited.at(0);
          added.scale = 1024;
          added.uniqueID = 0xFFFFFF00u;
          added.pos[0] += 20;
          edited.push_back(added);
          auto added_object = edited_objects.empty() ? ENTRY_MODF{} : edited_objects.at(0);
          added_object.scale = 1024;
          added_object.uniqueID = 0xFFFFFF01u;
          edited_objects.push_back(added_object);
        } else if (scenario == 3) {
          if (!edited.empty()) edited.pop_back();
          if (!edited_objects.empty()) edited_objects.pop_back();
        }
        auto output = rewrite_obj1(bytes, record_bytes(edited), record_bytes(edited_objects));
        auto saved = parse_chunks(output, "saved");
        require((find_chunk(saved, fourcc('M','L','D','L')) != nullptr) == had_lod, "Optional MLDL presence changed");
        require((find_chunk(saved, fourcc('M','L','F','D')) != nullptr) == had_groups, "Optional MLFD presence changed");
        require(find_chunk(saved, fourcc('M','L','D','D'))->size == edited.size() * sizeof(ENTRY_MDDF), "Doodad count wrong");
        require(find_chunk(saved, fourcc('M','L','M','D'))->size == edited_objects.size() * sizeof(LodMapObject), "WMO count wrong");
        require(rewrite_obj1(output, record_bytes(edited), record_bytes(edited_objects)) == output, "Repeated save is not stable");
        auto saved_doodads = placement_records<ENTRY_MDDF>(output, *find_chunk(saved, fourcc('M','L','D','D')), "saved MLDD");
        for (auto const& entry : edited) {
          auto found = std::find_if(saved_doodads.begin(), saved_doodads.end(), [&](auto const& item) { return item.uniqueID == entry.uniqueID && item.nameID == entry.nameID; });
          require(found != saved_doodads.end() && std::equal(std::begin(entry.pos), std::end(entry.pos), std::begin(found->pos)), "Edited position missing");
        }
        std::cout << "PASS fixture " << fixture << " scenario " << scenario << " MLDL=" << had_lod << '\n';
      }
      if (had_lod) {
        auto malformed = replace_top_level_chunk(bytes, fourcc('M','L','D','L'), make_chunk(fourcc('M','L','D','L'), {}));
        bool rejected = false;
        try { rewrite_obj1(malformed, record_bytes(doodads), record_bytes(objects)); }
        catch (std::runtime_error const&) { rejected = true; }
        require(rejected, "Malformed present MLDL accepted");
        std::cout << "PASS malformed MLDL rejected\n";
      }
    }
  } catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
