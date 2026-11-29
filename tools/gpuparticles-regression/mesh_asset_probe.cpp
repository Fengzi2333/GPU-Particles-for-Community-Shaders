#include "../../CommunityShaders/src/Features/GPUParticlesMeshObj.h"
#include <iostream>
#include <sstream>

using namespace GPUParticlesMesh::Asset;
namespace
{
	int assertions = 0, failures = 0;
	void Check(bool value, const char* name)
	{
		++assertions;
		if (!value) { ++failures; std::cerr << "FAIL " << name << '\n'; }
		else std::cout << "PASS " << name << '\n';
	}
	SourceIdentity Source() { return { "meshes/test.obj", "OBJ", 1, 7, 0 }; }
	const std::string triangle = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
	Result<ObjDocument> Obj(std::string_view text, Limits limits = {}) { return ParseObj(text, Source(), limits); }
	bool Near(float a, float b) { return std::abs(a - b) < 0.0001f; }
	void Reject(std::string_view text, const char* name) { Check(!Obj(text), name); }
}
int main(int argc, char**)
{
#ifdef _MSC_FULL_VER
	std::cout << "MSC_FULL_VER=" << _MSC_FULL_VER << '\n';
#endif
	auto basic = Obj(triangle);
	Check(bool(basic), "triangle import");
	if (!basic) { std::cerr << basic.error().message << '\n'; return 2; }
	Check(basic->data.vertices.size() == 3 && basic->data.indices.size() == 3, "triangle counts");
	Check(bool(Validate(basic->data)), "normalized asset validates");
	Check(Near(basic->data.vertices[0].normal[2], 1), "generated geometric normal");
	Check(basic->data.bounds.maximum == Float3{1,1,0}, "bounds preserve author coordinates");
	Check(Near(basic->data.vertices[0].tangent[3], 1), "degenerate UV deterministic frame");
	Check(basic->data.source.contentGeneration == 7, "source generation preserved");
	// A valid but non-UV-derived authored frame must survive normalization (NIF).
	Data authored = basic->data;
	for (auto& v : authored.vertices) v.tangent = { 1, 0, 0, -1 };
	auto preserved = Normalize(std::move(authored));
	Check(preserved && preserved->vertices[0].tangent == Float4{1,0,0,-1}, "authored NIF tangent frame preserved");
	if (argc > 1) { std::cout << "ASSERTIONS=" << assertions << " FAILURES=" << failures << '\n'; return failures ? 1 : 0; }

	auto negative = Obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvn 0 0 2\nf -3/-3/-1 -2/-2/-1 -1/-1/-1\n");
	Check(negative && Near(negative->data.vertices[0].normal[2], 1), "independent negative v vt vn indices");
	auto independent = Obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0.2 0.4\nvt 0.8 0.1\nvt 0.6 0.9\nvn 0 0 -1\nf 1/3/1 2/1/1 3/2/1\n");
	Check(independent && Near(independent->data.vertices[0].uv[0], .6f) && Near(independent->data.vertices[0].normal[2], -1), "independent attribute correspondence");
	auto concave = Obj("v 0 0 0\nv 3 0 0\nv 3 3 0\nv 1.5 1 0\nv 0 3 0\nf 1 2 3 4 5\n");
	Check(concave && concave->data.indices.size() == 9, "concave polygon three ears");
	if (concave) {
		double area = 0;
		for (std::size_t i = 0; i < 9; i += 3) { auto a = concave->data.vertices[concave->data.indices[i]].position, b = concave->data.vertices[concave->data.indices[i+1]].position, c = concave->data.vertices[concave->data.indices[i+2]].position; area += Detail::Cross(Detail::Sub(b,a),Detail::Sub(c,a))[2] / 2; }
		Check(std::abs(area - 6) < 0.0001, "concave triangulation signed area oracle");
	}
	auto clockwise = Obj("v 0 0 0\nv 3 0 0\nv 3 3 0\nv 1.5 1 0\nv 0 3 0\nf 5 4 3 2 1\n");
	Check(clockwise && clockwise->data.vertices[0].normal[2] < 0, "clockwise concave winding preserved");
	const std::string bent = "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\n";
	auto smooth = Obj(bent + "s 1\nf 1 2 3\nf 1 4 2\n");
	auto hard = Obj(bent + "s off\nf 1 2 3\nf 1 4 2\n");
	Check(smooth && smooth->data.vertices.size() == 4 && Near(smooth->data.vertices[0].normal[1], std::sqrt(.5f)), "smoothing group area normal");
	Check(hard && hard->data.vertices.size() == 6 && Near(hard->data.vertices[0].normal[1], 0), "hard edge split");
	auto smoothingSeam = Obj(bent + "vt 0 0\nvt 1 0\nvt 0 1\nvt .5 .5\ns 1\nf 1/1 2/2 3/3\nf 1/4 4/2 2/3\n");
	Check(smoothingSeam && Near(smoothingSeam->data.vertices[0].normal[1], std::sqrt(.5f)), "smoothing normals across UV seam");
	auto mirrored = Obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nv -1 0 0\nvt 0 0\nvt 1 0\nvt 0 1\ns 1\nf 1/1 2/2 3/3\nf 1/1 3/3 4/2\n");
	Check(mirrored && mirrored->data.vertices.size() == 6, "mirrored UV shared vertex split");
	if (mirrored) Check(mirrored->data.vertices[mirrored->data.indices[0]].tangent[3] == -mirrored->data.vertices[mirrored->data.indices[3]].tangent[3], "mirrored UV opposite handedness");
	auto groups = Obj(bent + "g front\nusemtl red\nf 1 2 3\ng side\nusemtl blue\nf 1 4 2\n");
	Check(groups && groups->data.submeshes.size() == 2 && groups->data.submeshes[0].name == "front" && groups->data.submeshes[1].firstIndex == 3 && groups->data.triangleMaterials == std::vector<std::uint32_t>{1,2}, "group usemtl contiguous material ranges");
	auto colors = Obj("v 0 0 0 1 0 .5 .75\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
	Check(colors && colors->data.hasVertexColors && colors->data.vertices[0].color[3] == .75f, "optional vertex color owned");
	auto homogeneous = Obj("v 0 0 0 2\nv 2 0 0 2\nv 0 2 0 2\nf 1 2 3\n");
	Check(homogeneous && homogeneous->data.bounds.maximum[0] == 1, "homogeneous position divide");
	auto uvOne = Obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nvt .5\nf 1/1 2/1 3/1\n");
	Check(bool(uvOne), "one-component texture coordinate");
	Reject("", "empty rejected"); Reject("# comments only\n", "comments only rejected");
	Reject("v nan 0 0\n", "NaN rejected"); Reject("v inf 0 0\n", "Inf rejected"); Reject("v 1e999 0 0\n", "numeric overflow rejected");
	Reject("v 0 0 0\nv 1 0 0\nv 2 0 0\nf 1 2 3\n", "collinear triangle rejected");
	Reject(triangle + "f 0 2 3\n", "zero OBJ index rejected"); Reject(triangle + "f -4 2 3\n", "negative index underflow rejected");
	Reject(triangle + "f 4 2 3\n", "positive index overflow rejected"); Reject(triangle + "f 9223372036854775808 2 3\n", "int64 index overflow rejected");
	Reject(triangle + "f 1// 2 3\n", "truncated corner rejected"); Reject(triangle + "f 1/1 2 3\n", "missing UV source rejected");
	Reject(triangle + "f 1 2\n", "two-corner face rejected"); Reject(triangle + "f 1 1 2\n", "duplicate face vertex rejected");
	Reject("v 0 0 0\nv 2 2 0\nv 0 2 0\nv 2 0 0\nf 1 2 3 4\n", "bowtie rejected");
	Reject("v 0 0 0\nv 3 0 0\nv 0 2 0\nv 2 2 0\nv 1 -1 0\nf 1 2 3 4 5\n", "nonzero area self intersection rejected");
	Reject("v 0 0 0\nv 1 0 0\nv 1 1 1\nv 0 1 0\nf 1 2 3 4\n", "nonplanar polygon rejected");
	Reject(triangle + "l 1 2\n", "unsupported line geometry not silently dropped"); Reject(triangle + "s -1\n", "negative smoothing group rejected");
	Reject(triangle + "mtllib ../bad.mtl\n", "MTL traversal rejected"); Reject(triangle + "mtllib C:/bad.mtl\n", "MTL drive rejected"); Reject(triangle + "mtllib \\\\host\\bad.mtl\n", "MTL UNC rejected");
	Limits limited; limited.fileBytes = triangle.size()-1; Check(!Obj(triangle,limited), "file byte limit precheck");
	limited = {}; limited.cpuBytes = 1; Check(!Obj(triangle,limited), "CPU byte limit precheck");
	limited = {}; limited.lineBytes = 6; Check(!Obj(triangle,limited), "line byte limit precheck");
	limited = {}; limited.vertices = 2; Check(!Obj(triangle,limited), "vertex count limit precheck");
	limited = {}; limited.triangles = 0; Check(!Obj(triangle,limited), "triangle count limit precheck");
	limited = {}; limited.materials = 1; Check(!Obj(triangle+"usemtl overflow\n",limited), "material count limit precheck");
	limited = {}; limited.submeshes = 0; Check(!Obj(triangle,limited), "submesh count limit precheck");
	Check(!ParseObj(triangle,Source(),{},1), "polygon CPU work limit");
	limited = {}; limited.vertices = 5; Check(!Obj("v 0 0 0\nv 1 0 0\nv 0 1 0\nv -1 0 0\nvt 0 0\nvt 1 0\nvt 0 1\ns 1\nf 1/1 2/2 3/3\nf 1/1 3/3 4/2\n",limited), "tangent split count checked");
	for (auto path : {"../escape", "C:relative", "C:/absolute", "//host/share", "\\root", "a/../b", "a/CON.dds", "a/b:stream", "a/b.", "a/b "}) Check(!ResolvePath("meshes/test.obj",path), "dependency path escape negative control");
	auto dependency = ResolvePath("meshes/test.obj", "textures/a.dds");
	Check(dependency && *dependency == "meshes/textures/a.dds", "root relative dependency identity");
	auto mtl = ParseMtl("newmtl red\nKd .2 .4 .6\nd .75\nKe 2 1 0\nPm .8\nPr .25\nmap_Kd textures/color.dds\nmap_d textures/opacity.dds\nmap_Ke textures/glow.dds\nnorm textures/normal.dds\nmap_Pm textures/metal.dds\nmap_Pr textures/rough.dds\nmap_AO textures/ao.dds\n", "meshes/materials.mtl");
	Check(mtl && mtl->size() == 1 && Near((*mtl)[0].metallic,.8f) && Near((*mtl)[0].baseColor[3],.75f) && (*mtl)[0].explicitMetallicRoughness, "MTL constants explicit PBR whitelist");
	Check(mtl && (*mtl)[0].baseColorTexture.colorSpace == ColorSpace::SRGB && (*mtl)[0].normalTexture.colorSpace == ColorSpace::Linear && (*mtl)[0].emissionTexture.colorSpace == ColorSpace::SRGB && (*mtl)[0].roughnessTexture.path == "meshes/textures/rough.dds", "MTL texture roles and dependency identity");
	auto legacy = ParseMtl("newmtl old\nNs 1000\nKs 1 1 1\nNi 1.5\nillum 2\nTr .3\n", "old.mtl");
	Check(legacy && !(*legacy)[0].explicitMetallicRoughness && (*legacy)[0].roughness == 1 && (*legacy)[0].metallic == 0 && Near((*legacy)[0].baseColor[3],.7f), "Ns Ks never silently mapped to PBR");
	Check(!ParseMtl("newmtl a\nmap_Kd ../escape.dds\n","m.mtl"), "texture traversal rejected");
	Check(!ParseMtl("newmtl a\nmap_Kd -s 1 1 1 a.dds\n","m.mtl"), "unsupported MTL options explicit failure");
	Check(!ParseMtl("newmtl a\nPm 2\n","m.mtl"), "invalid PBR scalar rejected");
	Check(!ParseMtl("newmtl a\nKd nan 0 0\n","m.mtl"), "nonfinite MTL rejected");
	Check(!ParseMtl("newmtl a\nnewmtl a\n","m.mtl"), "duplicate MTL names rejected");
	Check(!ParseMtl("Kd 1 1 1\n","m.mtl"), "MTL missing declaration rejected");
	Check(!ParseMtl("newmtl a\nunknown 1\n","m.mtl"), "unknown MTL statement rejected");
	Check(!ParseMtl("","m.mtl"), "empty MTL rejected");
	const auto objWithMtl = triangle + "mtllib colors.mtl\nusemtl red\nf 1 2 3\n";
	int loads = 0;
	auto imported = ImportObj(objWithMtl, Source(), [&](std::string_view path)->Result<std::string>{ ++loads; Check(path=="meshes/colors.mtl","loader receives confined dependency"); return "newmtl red\nKd 1 0 0\n"; });
	Check(imported && loads == 1 && imported->materials[1].baseColor == Float4{1,0,0,1}, "complete OBJ MTL transaction");
	Check(!ImportObj(objWithMtl,Source(),{}), "required missing loader rejects whole asset");
	Check(!ImportObj(triangle+"usemtl missing\nf 1 2 3\n",Source(),{}), "unresolved used material rejects whole asset");
	Check(!ImportObj(objWithMtl,Source(),[](auto)->Result<std::string>{return Fail(ErrorCode::Path,"cannot safely open");}), "loader structured error preserved");
	Check(!ImportObj(objWithMtl,Source(),[](auto)->Result<std::string>{return "newmtl other\n";}), "missing material declaration rejects whole asset");
	Data broken = basic->data; broken.indices[0] = UINT32_MAX; Check(!Validate(broken), "assembled index range negative control");
	broken = basic->data; broken.triangleMaterials.clear(); Check(!Validate(broken), "assembled missing material negative control");
	broken = basic->data; broken.submeshes[0].indexCount = 0; Check(!Validate(broken), "assembled submesh coverage negative control");
	broken = basic->data; broken.vertices[0].position[0] = INFINITY; Check(!Normalize(std::move(broken)), "assembled nonfinite rejected");
	broken = basic->data; broken.vertices[0].tangent[3] = .5f; Check(!Normalize(std::move(broken)), "malformed authored tangent rejected");
	broken = basic->data; broken.vertices[0].tangent = {}; Check(!Normalize(std::move(broken)), "mixed authored missing tangent rejected");
	broken = basic->data; broken.materials[0].baseColor[3] = -1; Check(!Validate(broken), "assembled invalid opacity rejected");
	broken = basic->data; broken.bounds.maximum[0] = .1f; Check(!Validate(broken), "assembled invalid bounds rejected");
	limited = {}; limited.cpuBytes = 32; Check(!Normalize(basic->data,limited), "normalization memory precheck");
	Check(sizeof(Vertex)==64 && offsetof(Vertex,tangent)==32, "unified vertex ABI pinned");
	Check(Limits{}.fileBytes == 134217728 && Limits{}.cpuBytes == 536870912 && Limits{}.vertices == 1048576 && Limits{}.triangles == 1048576 && Limits{}.materials == 1024 && Limits{}.submeshes == 1024 && Limits{}.lineBytes == 1048576, "approved CPU defaults pinned");
	Check(!ImportObj(triangle + "usemtl default\nf 1 2 3\n",Source(),{}), "explicit default material must resolve too");
	auto namedDefault = ImportObj(triangle + "mtllib d.mtl\nusemtl default\nf 1 2 3\n",Source(),[](auto)->Result<std::string>{return "newmtl default\nKd 1 0 0\n";});
	Check(namedDefault && namedDefault->materials[0].baseColor == Float4{1,1,1,1} && namedDefault->materials[1].baseColor == Float4{1,0,0,1} && namedDefault->triangleMaterials == std::vector<std::uint32_t>{0,1}, "implicit white independent from authored default material");
	Check(!ParseMtl("newmtl a\nbump height.dds\n","m.mtl"), "height bump never mislabelled tangent normal");
	limited = {}; limited.cpuBytes = 1; Check(!ParseMtl("newmtl a\n", "m.mtl", limited), "MTL CPU allocation precheck");
	limited = {}; limited.materials = 1; Check(!ParseMtl("newmtl a\nnewmtl b\n", "m.mtl", limited), "MTL material count precheck");
	limited = {}; limited.fileBytes = 1; Check(!ParseMtl("newmtl a\n", "m.mtl", limited), "MTL file size precheck");
	Check(!ImportObj(objWithMtl,Source(),[](auto)->Result<std::string>{throw std::runtime_error("safe opening failed");}), "throwing dependency loader isolated");
	Check(!ImportObj(objWithMtl + "mtllib other.mtl\n",Source(),[](auto)->Result<std::string>{return "newmtl red\n";}), "conflicting libraries reject whole transaction");
	std::string nulText = triangle; nulText.push_back('\0'); Check(!Obj(nulText), "embedded NUL rejected");
	auto errorLine = Obj(triangle + "f 0 2 3\n"); Check(!errorLine && errorLine.error().line == 5 && errorLine.error().code == ErrorCode::Index, "structured reason preserves physical line");
	Data raw = basic->data; for (auto& v : raw.vertices) { v.normal = {}; v.tangent = {}; }
	auto generated = Normalize(std::move(raw)); Check(generated && Near(generated->vertices[0].normal[2],1), "shared raw-data Normalize generates N and T");
	broken = basic->data; broken.materials[0].baseColorTexture.path = "../escape.dds"; Check(!Validate(broken), "assembled texture path escape rejected");
	broken = basic->data; broken.source.path = "D:/escape.obj"; Check(!Validate(broken), "assembled identity path escape rejected");
	limited = {}; limited.fileBytes = triangle.size(); limited.vertices = 3; limited.triangles = 1; limited.materials = 1; limited.submeshes = 1;
	Check(bool(Obj(triangle,limited)), "exact configured byte and count bounds accepted");
	limited = {}; limited.lineBytes = 7; Check(bool(Obj(triangle,limited)), "exact line length accepted");
	broken = basic->data; broken.materials[0].name.assign(8192,'x'); limited = {}; limited.cpuBytes = 4096; Check(!Validate(broken,limited), "owned metadata strings counted in CPU cap");
	Reject("v 0 0 0\nv 1e30 0 0\nv 0 1e30 0\nf 1 2 3\n", "derived geometry arithmetic overflow rejected");
	// 65,538 actual owned vertices, not a Python reimplementation or an R16 stub.
	std::ostringstream large;
	for (int face = 0; face < 21846; ++face) { large << "v " << face*2 << " 0 0\nv " << face*2+1 << " 0 0\nv " << face*2 << " 1 0\n"; }
	for (int face = 0; face < 21846; ++face) large << "f " << face*3+1 << ' ' << face*3+2 << ' ' << face*3+3 << '\n';
	auto largeObj = Obj(large.str());
	if (!largeObj) std::cerr << "LARGE_DIAGNOSTIC " << largeObj.error().message << '\n';
	Check(largeObj && largeObj->data.vertices.size() == 65538 && *std::max_element(largeObj->data.indices.begin(),largeObj->data.indices.end()) == 65537, "OBJ genuine 32-bit indices above 65535");
	Check(largeObj && bool(Validate(largeObj->data)), "large owned asset complete validation");
	std::cout << "ASSERTIONS=" << assertions << " FAILURES=" << failures << '\n'; return failures ? 1 : 0;
}
