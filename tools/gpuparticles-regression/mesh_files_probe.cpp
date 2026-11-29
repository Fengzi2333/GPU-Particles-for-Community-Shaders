#include "../../CommunityShaders/src/Features/GPUParticlesMeshFiles.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshObj.h"

#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace Files = GPUParticlesMesh::Files;
namespace Asset = GPUParticlesMesh::Asset;
namespace fs = std::filesystem;
namespace
{
	int assertions = 0, failures = 0;
	void Check(bool value, const char* name)
	{
		++assertions;
		if (value) std::cout << "PASS " << name << '\n';
		else { ++failures; std::cerr << "FAIL " << name << '\n'; }
	}
	void Fixture(const fs::path& path, std::string_view bytes)
	{
		if (bytes.size() > MAXDWORD) throw std::runtime_error("Fixture exceeds DWORD write range");
		Files::Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
		if (file.Get() == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot create fresh fixture");
		DWORD written = 0;
		if (!WriteFile(file.Get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) || written != bytes.size()) throw std::runtime_error("Cannot write complete fixture");
	}
	bool SameFile(const fs::path& left, const fs::path& right)
	{
		Files::Handle a(CreateFileW(left.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
		Files::Handle b(CreateFileW(right.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
		BY_HANDLE_FILE_INFORMATION x{}, y{};
		return a.Get() != INVALID_HANDLE_VALUE && b.Get() != INVALID_HANDLE_VALUE && GetFileInformationByHandle(a.Get(), &x) && GetFileInformationByHandle(b.Get(), &y) && x.dwVolumeSerialNumber == y.dwVolumeSerialNumber && x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
	}
	bool HasReparseAttribute(const fs::path& path)
	{
		const DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
	}
	bool PathFailure(const Asset::Result<Files::OpenedFile>& opened) { return !opened && opened.error().code == Asset::ErrorCode::Path; }
}
static_assert(!std::is_copy_constructible_v<Files::Handle> && std::is_move_constructible_v<Files::Handle>);
static_assert(!std::is_copy_constructible_v<Files::ContentRoot>);

int wmain(int argc, wchar_t** argv)
{
	try {
		if (argc != 2) throw std::runtime_error("Pass the fresh evidence directory containing this executable");
		std::array<wchar_t, 32768> module{};
		const DWORD moduleLength = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
		if (!moduleLength || moduleLength >= module.size()) throw std::runtime_error("Cannot verify executable location");
		const fs::path evidence(argv[1]);
		if (!fs::equivalent(evidence, fs::path(module.data()).parent_path())) throw std::runtime_error("Fixture scope must equal the executable's evidence directory");
		const auto content = evidence / L"content";
		const auto outside = evidence / L"content-sibling";
		if (!fs::is_directory(content / L"nested" / L"textures") || !fs::is_directory(outside)) throw std::runtime_error("Runner must create isolated fixture directories first");
		std::cout << "SCOPE=loose-asset file capability; no packed/game/runtime integration claim\n";
#ifdef _MSC_FULL_VER
		std::cout << "MSC_FULL_VER=" << _MSC_FULL_VER << '\n';
#endif
		const std::string plain = "owned-content\n";
		const std::string unicodeContent = "UTF-8: \xE6\xB5\x8B\xE8\xAF\x95 \xC3\xA9\n";
		Fixture(content / L"plain.txt", plain);
		Fixture(content / L"empty.txt", "");
		Fixture(content / L"nested" / L"child.txt", "nested content\n");
		Fixture(content / L"\u6D4B\u8BD5-\u00E9.txt", unicodeContent);
		Fixture(outside / L"secret.txt", "sibling secret\n");
		Fixture(content / L"locked.txt", "locked original\n");
		Fixture(content / L"replacement.txt", "replacement candidate\n");
		Fixture(content / L"busy.txt", "busy writer fixture\n");
		const std::string obj = "mtllib nested/materials.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl painted\nf 1 2 3\n";
		const std::string mtl = "newmtl painted\nKd .2 .4 .6\nd .75\nPm .8\nPr .25\nmap_Kd textures/albedo.dds\n";
		Fixture(content / L"model.obj", obj);
		Fixture(content / L"nested" / L"materials.mtl", mtl);
		Fixture(content / L"nested" / L"textures" / L"albedo.dds", "texture dependency fixture; not a decoded DDS\n");
		Check(HasReparseAttribute(content / L"escape"), "escape fixture is a real reparse directory");
		Check(HasReparseAttribute(content / L"inside"), "inside fixture is a real reparse directory");
		Check(SameFile(content / L"escape" / L"secret.txt", outside / L"secret.txt"), "escape junction actually reaches sibling physical file");
		Check(SameFile(content / L"inside" / L"child.txt", content / L"nested" / L"child.txt"), "inside junction actually reaches nested physical file");

		auto openedRoot = Files::ContentRoot::Open(content);
		Check(bool(openedRoot), "open authorized existing content root");
		if (!openedRoot) throw std::runtime_error(openedRoot.error().message);
		auto root = std::move(*openedRoot);
		Check(!Files::ContentRoot::Open(evidence / L"absent-root"), "missing content root rejected");
		Check(!Files::ContentRoot::Open(content / L"plain.txt"), "regular file cannot become content root");
		Check(!Files::ContentRoot::Open(fs::path{}), "empty content root rejected");
		{
			Files::Handle deletion(CreateFileW(content.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
			const DWORD error = GetLastError();
			std::cout << "ROOT_DELETE_ACCESS_WIN32=" << error << '\n';
			Check(deletion.Get() == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION, "live root capability blocks root replacement access");
		}
		auto file = root.OpenFile("plain.txt", plain.size());
		Check(file && file->bytes == plain.size() && file->reference == "plain.txt", "regular file exact open byte bound accepted");
		if (file) {
			auto text = file->ReadAll(plain.size()); Check(text && *text == plain, "read bytes through validated opened handle");
			auto again = file->ReadAll(plain.size()); Check(again && *again == plain, "same handle rewinds for repeated read");
			auto limited = file->ReadAll(plain.size() - 1); Check(!limited && limited.error().code == Asset::ErrorCode::Limit, "ReadAll checks byte bound before allocation");
			BY_HANDLE_FILE_INFORMATION actual{};
			Check(GetFileInformationByHandle(file->handle.Get(), &actual) && actual.nFileIndexHigh == file->identity.nFileIndexHigh && actual.nFileIndexLow == file->identity.nFileIndexLow && CompareFileTime(&actual.ftLastWriteTime, &file->identity.ftLastWriteTime) == 0, "stored identity matches the actual opened file");
			auto saved = file->identity;
			file->identity.nFileSizeLow ^= 1;
			auto wrongSize = file->ReadAll(plain.size()); Check(!wrongSize && wrongSize.error().code == Asset::ErrorCode::Path, "cached size mismatch negative control rejected");
			file->identity = saved; file->identity.ftLastWriteTime.dwLowDateTime ^= 1;
			auto wrongTime = file->ReadAll(plain.size()); Check(!wrongTime && wrongTime.error().code == Asset::ErrorCode::Path, "cached mtime mismatch negative control rejected");
			file->identity = saved;
			Check(bool(file->ReadAll(plain.size())), "identity negative controls restored without modifying fixture");
			auto moved = std::move(*file);
			Check(file->handle.Get() == INVALID_HANDLE_VALUE && bool(moved.ReadAll(plain.size())), "move-only opened handle transfers ownership safely");
		}
		auto tooLarge = root.OpenFile("plain.txt", plain.size() - 1);
		Check(!tooLarge && tooLarge.error().code == Asset::ErrorCode::Limit, "OpenFile rejects physical file exceeding byte cap");
		auto empty = root.OpenFile("empty.txt", 0);
		Check(empty && empty->bytes == 0, "zero-byte file opens under zero cap");
		if (empty) { auto text = empty->ReadAll(0); Check(text && text->empty(), "zero-byte same-handle read succeeds"); }
		Check(PathFailure(root.OpenFile("missing.txt", 4096)), "missing asset returns structured path failure");
		Check(PathFailure(root.OpenFile("nested", 4096)), "directory rejected as file");
		auto unicode = root.OpenFile("\xE6\xB5\x8B\xE8\xAF\x95-\xC3\xA9.txt", 4096);
		Check(bool(unicode), "valid UTF-8 authored filename opens real Unicode file");
		if (unicode) { auto text = unicode->ReadAll(4096); Check(text && *text == unicodeContent, "UTF-8 file bytes preserved exactly"); }
		auto backslash = root.OpenFile("nested\\child.txt", 4096);
		Check(backslash && backslash->reference == "nested/child.txt", "backslash dependency normalized to stable reference");
		auto inside = root.OpenFile("inside/child.txt", 4096);
		Check(bool(inside), "real root-contained junction permitted");
		if (inside) { auto text = inside->ReadAll(4096); Check(text && *text == "nested content\n", "root-contained junction handle reads target bytes"); }
		auto escaped = root.OpenFile("escape/secret.txt", 4096);
		Check(!escaped && escaped.error().code == Asset::ErrorCode::Path && escaped.error().message.find("reparse target escapes") != std::string::npos, "real junction escape rejected by opened physical final path");
		for (auto reference : { "", "../content-sibling/secret.txt", "nested/../../content-sibling/secret.txt", "nested\\..\\plain.txt", "C:plain.txt", "C:/plain.txt", "\\\\host\\share\\plain.txt", "\\\\?\\C:\\plain.txt", "\\\\.\\NUL", "/plain.txt", "CON", "NUL.txt", "nested/COM1.txt", "plain.txt:stream", "plain.txt.", "nested//child.txt" }) {
			auto rejected = root.OpenFile(reference, 4096);
			std::cout << "LEXICAL_CASE=" << reference << '\n';
			Check(!rejected && rejected.error().code == Asset::ErrorCode::Path && rejected.error().message == "Unsafe relative asset reference", "unsafe/device/traversal path rejected before opening");
		}
		const std::string embeddedNul("plain.txt\0missing", 17);
		Check(PathFailure(root.OpenFile(embeddedNul, 4096)), "embedded NUL cannot truncate authored reference");
		for (const std::string invalid : { std::string("\xC0\xAF.txt"), std::string("\xED\xA0\x80.txt"), std::string("\xE2\x82") }) {
			auto rejected = root.OpenFile(invalid, 4096);
			Check(!rejected && rejected.error().code == Asset::ErrorCode::Path && rejected.error().message.find("UTF-8") != std::string::npos, "invalid UTF-8 rejected without substitution");
		}
		{
			auto locked = root.OpenFile("locked.txt", 4096); Check(bool(locked), "open sharing-locked fixture");
			if (locked) {
				Files::Handle write(CreateFileW((content / L"locked.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
				const DWORD writeError = GetLastError(); std::cout << "WRITE_ACCESS_WIN32=" << writeError << '\n';
				Check(write.Get() == INVALID_HANDLE_VALUE && writeError == ERROR_SHARING_VIOLATION, "live opened asset denies concurrent write access");
				const BOOL replaced = MoveFileExW((content / L"replacement.txt").c_str(), (content / L"locked.txt").c_str(), MOVEFILE_REPLACE_EXISTING);
				const DWORD replaceError = GetLastError(); std::cout << "REPLACE_WIN32=" << replaceError << '\n';
				Check(!replaced, "live opened asset denies actual file replacement operation");
				auto text = locked->ReadAll(4096); Check(text && *text == "locked original\n", "locked handle retains original complete bytes");
				Check(fs::exists(content / L"replacement.txt"), "failed replace retains replacement candidate fixture");
			}
		}
		{
			Files::Handle writer(CreateFileW((content / L"busy.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
			Check(writer.Get() != INVALID_HANDLE_VALUE, "preexisting writer fixture successfully opened");
			Check(PathFailure(root.OpenFile("busy.txt", 4096)), "preexisting writer prevents falsely immutable asset open");
		}
		Check(bool(root.OpenFile("busy.txt", 4096)), "asset opens once prior writer handle closes");

		// This uses production ImportObj and the production ContentRoot callback,
		// not a mock canonical-path oracle or a second parser implementation.
		Asset::Limits limits;
		int dependencyLoads = 0;
		Asset::LoadText loader = [&](std::string_view reference) -> Asset::Result<std::string> {
			++dependencyLoads;
			Check(reference == "nested/materials.mtl", "OBJ loader receives owner-relative confined MTL identity");
			auto dependency = root.OpenFile(reference, limits.fileBytes);
			if (!dependency) return std::unexpected(dependency.error());
			return dependency->ReadAll(limits.fileBytes);
		};
		auto model = root.OpenFile("model.obj", limits.fileBytes);
		Check(bool(model), "real OBJ file opened through content-root capability");
		if (model) {
			auto text = model->ReadAll(limits.fileBytes); Check(bool(text), "real OBJ same-handle bounded read");
			if (text) {
				auto asset = Asset::ImportObj(*text, Asset::SourceIdentity{ "model.obj", "OBJ", 1, 1, 0 }, loader, limits);
				Check(asset && dependencyLoads == 1 && asset->indices.size() == 3 && bool(Asset::Validate(*asset)), "complete real OBJ plus MTL import transaction");
				if (asset) {
					const auto& material = asset->materials.at(asset->triangleMaterials.at(0));
					Check(material.name == "painted" && std::abs(material.baseColor[0] - .2f) < .0001f && material.baseColor[3] == .75f && material.explicitMetallicRoughness, "real MTL constants reach imported material slot");
					Check(material.baseColorTexture.path == "nested/textures/albedo.dds", "MTL texture dependency resolved beside real library");
					auto texture = root.OpenFile(material.baseColorTexture.path, limits.fileBytes);
					Check(texture && bool(texture->ReadAll(limits.fileBytes)), "real resolved texture dependency opened and read safely");
				}
			}
		}
		auto badDependency = Asset::ResolvePath("model.obj", "../content-sibling/secret.txt");
		Check(!badDependency, "derived dependency traversal denied by shared path layer");
		auto escapedImport = Asset::ImportObj("mtllib escape/secret.txt\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", Asset::SourceIdentity{ "escape-test.obj", "OBJ" }, [&](std::string_view reference) -> Asset::Result<std::string> {
			auto dependency = root.OpenFile(reference, limits.fileBytes); if (!dependency) return std::unexpected(dependency.error()); return dependency->ReadAll(limits.fileBytes);
		}, limits);
		Check(!escapedImport && escapedImport.error().code == Asset::ErrorCode::Path && escapedImport.error().message.find("reparse target escapes") != std::string::npos, "complete importer refuses actual escaped MTL dependency");
		// A separate fresh root proves namespace replacement behavior without moving
		// the content/junction fixtures or relying only on DELETE-access inference.
		const auto pinnedPath = evidence / L"pin-root";
		const auto renamedPath = evidence / L"pin-root-renamed";
		if (!fs::create_directory(pinnedPath)) throw std::runtime_error("Cannot create fresh root-pin fixture");
		Fixture(pinnedPath / L"marker.txt", "original root marker\n");
		auto pinnedRoot = Files::ContentRoot::Open(pinnedPath);
		Check(bool(pinnedRoot), "open independent directory-pin fixture");
		if (pinnedRoot) {
			const BOOL renamed = MoveFileExW(pinnedPath.c_str(), renamedPath.c_str(), 0);
			const DWORD renameError = GetLastError();
			std::cout << "ROOT_RENAME_SUCCEEDED=" << (renamed ? 1 : 0) << " ROOT_RENAME_WIN32=" << renameError << '\n';
			Check(!renamed, "live root capability blocks actual directory rename");
			if (renamed) {
				if (!fs::create_directory(pinnedPath)) throw std::runtime_error("Cannot create isolated replacement-root fixture");
				Fixture(pinnedPath / L"marker.txt", "replacement root marker\n");
				auto replacement = pinnedRoot->OpenFile("marker.txt", 4096);
				Check(!replacement, "original root capability refuses replacement directory namespace");
				if (replacement) {
					auto replacementText = replacement->ReadAll(4096);
					if (replacementText) std::cout << "ROOT_REPLACEMENT_READ=" << *replacementText;
				}
			}
		}
		std::cout << "FIXTURES_RETAINED=1 JUNCTIONS_RETAINED=1\n";
		std::cout << "ASSERTIONS=" << assertions << " FAILURES=" << failures << '\n';
		return failures ? 1 : 0;
	} catch (const std::exception& error) {
		std::cerr << "FATAL " << error.what() << '\n';
		std::cout << "ASSERTIONS=" << assertions << " FAILURES=" << failures << " FATAL=1\n";
		return 2;
	}
}
