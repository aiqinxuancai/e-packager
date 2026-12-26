#include "SupportLibraryPublicInfo.h"
#include "BuiltinTypeNames.h"
#include "CallableBinding.h"
#include "SourceTextCodec.h"
#include "SupportLibraryRuntime.h"
#include "RuntimeLogger.h"
#include "OperationStageTimer.h"
#include "e2txt.h"

#include <Windows.h>
#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <lib2.h>

#include "BundlePathUtils.h"
#include "FormControlPropertyCodec.h"
#include "CommonWindowEvents.h"
#include "PathHelper.h"
#include "ELanguageEnvironment.h"

namespace e2txt {

namespace {

constexpr std::uint32_t kMagicEncryptedSource = 1162630231u;
constexpr std::uint32_t kMagicEncryptedSourceTypeEStd = 0x00000001u;
constexpr std::uint32_t kMagicEncryptedSourceTypeEC = 0x00020001u;
constexpr std::uint32_t kMagicFileHeader1 = 1415007811u;
constexpr std::uint32_t kMagicFileHeader2 = 1196576837u;
constexpr std::uint32_t kMagicSection = 353465113u;
constexpr std::array<std::uint8_t, 4> kSectionNameNoKey = { 25, 115, 0, 7 };
constexpr size_t kEncryptedSecretIdLength = 32;
constexpr size_t kCryptoBlockLength = 4096;

constexpr std::int32_t kVarAttrByRef = 0x0002;
constexpr std::int32_t kVarAttrNullable = 0x0004;
constexpr std::int32_t kVarAttrArray = 0x0008;
constexpr std::int32_t kConstPageValue = 1;
constexpr std::int32_t kConstPageImage = 2;
constexpr std::int32_t kConstPageSound = 3;
constexpr std::uint32_t kSectionFolder = 0x0E007319u;
constexpr std::uint8_t kConstTypeEmpty = 22;
constexpr std::uint8_t kConstTypeNumber = 23;
constexpr std::uint8_t kConstTypeBool = 24;
constexpr std::uint8_t kConstTypeDate = 25;
constexpr std::uint8_t kConstTypeText = 26;
constexpr std::int16_t kConstAttrLongText = 0x0010;

bool ReadFileBytes(const std::string& path, std::vector<std::uint8_t>& outBytes);

SourceFileKind DetectSourceFileKindFromPath(const std::string& sourcePath)
{
	if (sourcePath.empty()) {
		return SourceFileKind::E;
	}

	std::string extension = Utf8PathToPath(sourcePath).extension().string();
	std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char ch) {
		return static_cast<char>(std::tolower(ch));
	});
	return extension == ".ec" ? SourceFileKind::EC : SourceFileKind::E;
}

#pragma pack(push, 1)
struct RawSectionHeader {
	std::uint32_t magic = 0;
	std::uint32_t infoChecksum = 0;
};

struct RawSectionInfo {
	std::uint8_t key[4] = {};
	char name[30] = {};
	std::int16_t reserveFill1 = 0;
	std::int32_t index = 0;
	std::int32_t flag1 = 0;
	std::int32_t dataChecksum = 0;
	std::int32_t dataLength = 0;
	std::int32_t reserveItems[10] = {};
};
#pragma pack(pop)

constexpr std::array<std::uint8_t, 256> kEcDefaultInitialStatus = {
	0xF0, 0x5E, 0x99, 0xA1, 0x88, 0xE3, 0x1E, 0xEE, 0x11, 0x9E, 0xC9, 0x97, 0x1B, 0x90, 0x4F, 0x7C,
	0x52, 0xCB, 0x82, 0xFA, 0x27, 0xDE, 0xF6, 0xA8, 0xDA, 0xD3, 0xB0, 0xCF, 0x56, 0xD6, 0x85, 0x42,
	0x1A, 0x9C, 0xB5, 0x0E, 0xB8, 0xED, 0x10, 0x1C, 0x24, 0x6A, 0x69, 0xCE, 0x87, 0x55, 0x1F, 0x96,
	0x6C, 0x7B, 0xBA, 0x65, 0x14, 0xAA, 0x2C, 0xDD, 0xA3, 0xB6, 0x7D, 0x63, 0xF5, 0xE9, 0x8E, 0x20,
	0x41, 0x23, 0x78, 0x8C, 0xFC, 0x22, 0x9F, 0xA6, 0xB4, 0x6F, 0xA7, 0x77, 0x59, 0xC0, 0xBF, 0x3A,
	0x30, 0xA2, 0x15, 0x2A, 0x53, 0x5D, 0x74, 0x4D, 0x93, 0xFB, 0xF7, 0x40, 0x73, 0x28, 0x6E, 0x76,
	0xD5, 0xB1, 0x2D, 0x95, 0x70, 0xF4, 0x3C, 0x34, 0xE5, 0x4C, 0x5B, 0xBB, 0x5F, 0x50, 0x58, 0x8D,
	0x6B, 0xB7, 0x61, 0x09, 0xF2, 0x48, 0xCA, 0x81, 0x37, 0x45, 0xEF, 0xD0, 0xBE, 0xD9, 0xD4, 0xE7,
	0x9D, 0x33, 0x91, 0x71, 0x2F, 0x3B, 0xE6, 0x0D, 0xFE, 0x79, 0x49, 0x67, 0x19, 0xA5, 0x08, 0xAF,
	0x80, 0xB2, 0xEB, 0x3E, 0xD2, 0xB9, 0xD1, 0x44, 0x57, 0x8F, 0x8A, 0x4B, 0x39, 0xF1, 0x66, 0xEA,
	0xE2, 0xDF, 0xF3, 0x7A, 0x98, 0xCD, 0xAB, 0x8B, 0x04, 0x62, 0x54, 0x16, 0x12, 0x43, 0x02, 0xD8,
	0x36, 0x72, 0x06, 0x7F, 0x25, 0xE0, 0x2E, 0x05, 0x0F, 0xFF, 0xAD, 0x03, 0x07, 0xE1, 0x94, 0x17,
	0xC1, 0x32, 0xC3, 0x51, 0xD7, 0xDB, 0xE8, 0xE4, 0x75, 0x3F, 0x01, 0x26, 0x4A, 0x29, 0x64, 0x47,
	0x86, 0x3D, 0xBD, 0xDC, 0x83, 0x2B, 0x68, 0x1D, 0x46, 0xEC, 0xC4, 0x9A, 0xC8, 0x31, 0x4E, 0xA9,
	0xA4, 0x35, 0x9B, 0xAC, 0x5C, 0x0B, 0x92, 0xCC, 0x0A, 0x84, 0x13, 0x0C, 0x00, 0xA0, 0xB3, 0x60,
	0x18, 0x5A, 0xC5, 0xC6, 0x89, 0x7E, 0x21, 0xF9, 0xC2, 0x6D, 0xBC, 0xC7, 0xAE, 0x38, 0xFD, 0xF8,
};

struct EncryptedSourceInfo {
	bool encrypted = false;
	bool cryptEc = false;
	std::uint32_t type = 0;
	size_t overtLength = 0;
	std::string passwordHint;
};

class Rc4Crypto {
public:
	Rc4Crypto(const std::vector<std::uint8_t>& key, const std::vector<std::uint8_t>& initialState)
		: m_state(initialState)
	{
		EmitKey(key);
	}

	Rc4Crypto(const std::vector<std::uint8_t>& key, const size_t stateLength)
		: m_state(stateLength)
	{
		for (size_t index = 0; index < stateLength; ++index) {
			m_state[index] = static_cast<std::uint8_t>(index);
		}
		EmitKey(key);
	}

	void Apply(std::uint8_t* data, const size_t length)
	{
		for (size_t offset = 0; offset < length; ++offset) {
			m_i = (m_i + 1) % m_state.size();
			m_j = (m_j + m_state[m_i]) % m_state.size();
			std::swap(m_state[m_i], m_state[m_j]);
			const auto keyByte = m_state[(m_state[m_i] + m_state[m_j]) % m_state.size()];
			if (data != nullptr) {
				data[offset] ^= keyByte;
			}
		}
	}

	void Skip(const size_t length)
	{
		Apply(nullptr, length);
	}

	void Fill(std::uint8_t* data, const size_t length)
	{
		std::fill_n(data, length, static_cast<std::uint8_t>(0));
		Apply(data, length);
	}

	const std::vector<std::uint8_t>& State() const
	{
		return m_state;
	}

private:
	void EmitKey(const std::vector<std::uint8_t>& key)
	{
		if (key.empty()) {
			return;
		}

		size_t index2 = 0;
		for (size_t index1 = 0; index1 < m_state.size(); ++index1) {
			index2 = (index2 + m_state[index1] + key[index1 % key.size()]) % m_state.size();
			std::swap(m_state[index1], m_state[index2]);
		}
	}

	std::vector<std::uint8_t> m_state;
	size_t m_i = 0;
	size_t m_j = 0;
};

std::uint32_t ReadLeU32(const std::uint8_t* data)
{
	return
		static_cast<std::uint32_t>(data[0]) |
		(static_cast<std::uint32_t>(data[1]) << 8) |
		(static_cast<std::uint32_t>(data[2]) << 16) |
		(static_cast<std::uint32_t>(data[3]) << 24);
}

void WriteLeU32(std::vector<std::uint8_t>& outBytes, const std::uint32_t value)
{
	outBytes.push_back(static_cast<std::uint8_t>(value & 0xFF));
	outBytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
	outBytes.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
	outBytes.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
}

bool ComputeMd5Bytes(
	const std::vector<std::uint8_t>& input,
	std::array<std::uint8_t, 16>& outHash,
	std::string* outError)
{
	HCRYPTPROV provider = 0;
	HCRYPTHASH hash = 0;
	auto releaseHandles = [&]() {
		if (hash != 0) {
			CryptDestroyHash(hash);
			hash = 0;
		}
		if (provider != 0) {
			CryptReleaseContext(provider, 0);
			provider = 0;
		}
	};

	if (!CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
		if (outError != nullptr) {
			*outError = "md5_provider_acquire_failed";
		}
		releaseHandles();
		return false;
	}
	if (!CryptCreateHash(provider, CALG_MD5, 0, 0, &hash)) {
		if (outError != nullptr) {
			*outError = "md5_create_failed";
		}
		releaseHandles();
		return false;
	}
	if (!input.empty() && !CryptHashData(hash, input.data(), static_cast<DWORD>(input.size()), 0)) {
		if (outError != nullptr) {
			*outError = "md5_hash_failed";
		}
		releaseHandles();
		return false;
	}
	DWORD hashLength = static_cast<DWORD>(outHash.size());
	if (!CryptGetHashParam(hash, HP_HASHVAL, outHash.data(), &hashLength, 0) || hashLength != outHash.size()) {
		if (outError != nullptr) {
			*outError = "md5_read_failed";
		}
		releaseHandles();
		return false;
	}
	releaseHandles();
	return true;
}

std::vector<std::uint8_t> BuildReversedMd5Text(const std::array<std::uint8_t, 16>& hash)
{
	static constexpr char kHexDigits[] = "0123456789abcdef";
	std::vector<std::uint8_t> out;
	out.reserve(kEncryptedSecretIdLength);
	for (size_t index = hash.size(); index > 0; --index) {
		const std::uint8_t byte = hash[index - 1];
		out.push_back(static_cast<std::uint8_t>(kHexDigits[(byte >> 4) & 0x0F]));
		out.push_back(static_cast<std::uint8_t>(kHexDigits[byte & 0x0F]));
	}
	return out;
}

bool BuildEncryptedSecretId(
	const std::string& password,
	const bool cryptEc,
	std::vector<std::uint8_t>& outSecretId,
	std::vector<std::uint8_t>& outIv,
	std::string* outError)
{
	const std::vector<std::uint8_t> passwordBytes(password.begin(), password.end());
	std::array<std::uint8_t, 16> hash = {};
	if (!ComputeMd5Bytes(passwordBytes, hash, outError)) {
		return false;
	}

	if (cryptEc) {
		const std::uint8_t low4bit7 = static_cast<std::uint8_t>(hash[7] & 0x0F);
		const std::uint8_t high4bit7 = static_cast<std::uint8_t>(hash[7] & 0xF0);
		const std::uint8_t low4bit8 = static_cast<std::uint8_t>(hash[8] & 0x0F);
		const std::uint8_t high4bit8 = static_cast<std::uint8_t>(hash[8] & 0xF0);
		hash[7] = static_cast<std::uint8_t>(high4bit7 | (high4bit8 >> 4));
		hash[8] = static_cast<std::uint8_t>((low4bit7 << 4) | low4bit8);

		Rc4Crypto ivBuilder(
			passwordBytes,
			std::vector<std::uint8_t>(kEcDefaultInitialStatus.begin(), kEcDefaultInitialStatus.end()));
		outIv = ivBuilder.State();
	}
	else {
		Rc4Crypto ivBuilder(passwordBytes, static_cast<size_t>(256));
		outIv = ivBuilder.State();
	}

	outSecretId = BuildReversedMd5Text(hash);
	return true;
}

bool ParseEncryptedSourceInfo(
	const std::vector<std::uint8_t>& inputBytes,
	EncryptedSourceInfo& outInfo,
	std::string* outError)
{
	outInfo = {};
	if (inputBytes.size() < sizeof(std::uint32_t) * 2) {
		return true;
	}
	if (ReadLeU32(inputBytes.data()) != kMagicEncryptedSource) {
		return true;
	}

	outInfo.encrypted = true;
	outInfo.type = ReadLeU32(inputBytes.data() + sizeof(std::uint32_t));
	if (outInfo.type == kMagicEncryptedSourceTypeEStd) {
		outInfo.overtLength = sizeof(std::uint32_t) * 2;
		return true;
	}
	if (outInfo.type == kMagicEncryptedSourceTypeEC) {
		if (inputBytes.size() < sizeof(std::uint32_t) * 3) {
			if (outError != nullptr) {
				*outError = "encrypted_source_header_truncated";
			}
			return false;
		}

		const auto hintLength = static_cast<std::int32_t>(ReadLeU32(inputBytes.data() + sizeof(std::uint32_t) * 2));
		if (hintLength < 0) {
			if (outError != nullptr) {
				*outError = "encrypted_source_hint_length_invalid";
			}
			return false;
		}

		outInfo.cryptEc = true;
		outInfo.overtLength = sizeof(std::uint32_t) * 3 + static_cast<size_t>(hintLength);
		if (inputBytes.size() < outInfo.overtLength) {
			if (outError != nullptr) {
				*outError = "encrypted_source_hint_truncated";
			}
			return false;
		}
		outInfo.passwordHint.assign(
			reinterpret_cast<const char*>(inputBytes.data() + sizeof(std::uint32_t) * 3),
			static_cast<size_t>(hintLength));
		return true;
	}

	if (outError != nullptr) {
		std::ostringstream stream;
		stream << "encrypted_source_type_unsupported: 0x"
			<< std::hex << std::uppercase << outInfo.type;
		*outError = stream.str();
	}
	return false;
}

void ApplyEStdTransform(
	std::vector<std::uint8_t>& bytes,
	const size_t overtLength,
	const std::vector<std::uint8_t>& secretId,
	const std::vector<std::uint8_t>& iv)
{
	Rc4Crypto keyTable({}, iv);
	size_t remainedOvert = overtLength;
	std::uint32_t blockIndex = 0;

	for (size_t offset = 0; offset < bytes.size(); offset += kCryptoBlockLength) {
		const size_t blockLength = (std::min)(kCryptoBlockLength, bytes.size() - offset);
		std::array<std::uint8_t, 40> blockKey = {};
		keyTable.Fill(blockKey.data(), 4);
		const std::uint32_t prefix = ReadLeU32(blockKey.data());
		const std::uint32_t suffix = prefix ^ blockIndex;
		++blockIndex;

		std::copy(secretId.begin(), secretId.end(), blockKey.begin() + 4);
		blockKey[36] = static_cast<std::uint8_t>(suffix & 0xFF);
		blockKey[37] = static_cast<std::uint8_t>((suffix >> 8) & 0xFF);
		blockKey[38] = static_cast<std::uint8_t>((suffix >> 16) & 0xFF);
		blockKey[39] = static_cast<std::uint8_t>((suffix >> 24) & 0xFF);

		Rc4Crypto blockCrypto(std::vector<std::uint8_t>(blockKey.begin(), blockKey.end()), static_cast<size_t>(256));
		blockCrypto.Skip(36);
		if (blockLength > remainedOvert) {
			blockCrypto.Skip(remainedOvert);
			blockCrypto.Apply(bytes.data() + offset + remainedOvert, blockLength - remainedOvert);
			remainedOvert = 0;
		}
		else {
			remainedOvert -= blockLength;
		}
	}
}

void ApplyEcTransform(
	std::vector<std::uint8_t>& bytes,
	const size_t overtLength,
	const std::vector<std::uint8_t>& secretId,
	const std::vector<std::uint8_t>& iv)
{
	Rc4Crypto keyTable({}, iv);
	size_t remainedOvert = overtLength;

	for (size_t offset = 0; offset < bytes.size(); offset += kCryptoBlockLength) {
		const size_t blockLength = (std::min)(kCryptoBlockLength, bytes.size() - offset);
		std::array<std::uint8_t, 40> blockKey = {};
		keyTable.Fill(blockKey.data(), 8);
		std::copy(secretId.begin(), secretId.end(), blockKey.begin() + 8);

		Rc4Crypto blockCrypto(
			std::vector<std::uint8_t>(blockKey.begin(), blockKey.end()),
			std::vector<std::uint8_t>(kEcDefaultInitialStatus.begin(), kEcDefaultInitialStatus.end()));
		if (blockLength > remainedOvert) {
			blockCrypto.Skip(remainedOvert);
			blockCrypto.Apply(bytes.data() + offset + remainedOvert, blockLength - remainedOvert);
			remainedOvert = 0;
		}
		else {
			remainedOvert -= blockLength;
		}
	}
}

bool NormalizeEcDecryptedModuleBytes(std::vector<std::uint8_t>& bytes, std::string* outError)
{
	if (bytes.size() < sizeof(std::uint32_t) * 2) {
		if (outError != nullptr) {
			*outError = "encrypted_source_body_too_small";
		}
		return false;
	}
	if (ReadLeU32(bytes.data()) != kMagicFileHeader1 || ReadLeU32(bytes.data() + sizeof(std::uint32_t)) != kMagicFileHeader2) {
		if (outError != nullptr) {
			*outError = "encrypted_source_body_header_invalid";
		}
		return false;
	}

	size_t offset = sizeof(std::uint32_t) * 2;
	while (offset < bytes.size()) {
		if (bytes.size() - offset < sizeof(RawSectionHeader) + sizeof(RawSectionInfo)) {
			if (outError != nullptr) {
				*outError = "encrypted_source_section_truncated";
			}
			return false;
		}

		RawSectionHeader header = {};
		std::memcpy(&header, bytes.data() + offset, sizeof(header));
		if (header.magic != kMagicSection) {
			if (outError != nullptr) {
				*outError = "encrypted_source_section_header_invalid";
			}
			return false;
		}

		RawSectionInfo info = {};
		std::memcpy(&info, bytes.data() + offset + sizeof(header), sizeof(info));
		info.dataLength ^= 1;
		if (info.dataLength < 0) {
			if (outError != nullptr) {
				*outError = "encrypted_source_section_length_invalid";
			}
			return false;
		}
		std::memcpy(bytes.data() + offset + sizeof(header), &info, sizeof(info));

		const size_t sectionLength =
			sizeof(RawSectionHeader) +
			sizeof(RawSectionInfo) +
			static_cast<size_t>(info.dataLength);
		if (bytes.size() - offset < sectionLength) {
			if (outError != nullptr) {
				*outError = "encrypted_source_section_body_truncated";
			}
			return false;
		}
		offset += sectionLength;
	}

	return true;
}

bool DenormalizeEcModuleBytesForEncryption(std::vector<std::uint8_t>& bytes, std::string* outError)
{
	if (bytes.size() < sizeof(std::uint32_t) * 2) {
		if (outError != nullptr) {
			*outError = "encrypt_source_body_too_small";
		}
		return false;
	}
	if (ReadLeU32(bytes.data()) != kMagicFileHeader1 || ReadLeU32(bytes.data() + sizeof(std::uint32_t)) != kMagicFileHeader2) {
		if (outError != nullptr) {
			*outError = "encrypt_source_body_header_invalid";
		}
		return false;
	}

	size_t offset = sizeof(std::uint32_t) * 2;
	while (offset < bytes.size()) {
		if (bytes.size() - offset < sizeof(RawSectionHeader) + sizeof(RawSectionInfo)) {
			if (outError != nullptr) {
				*outError = "encrypt_source_section_truncated";
			}
			return false;
		}

		RawSectionHeader header = {};
		std::memcpy(&header, bytes.data() + offset, sizeof(header));
		if (header.magic != kMagicSection) {
			if (outError != nullptr) {
				*outError = "encrypt_source_section_header_invalid";
			}
			return false;
		}

		RawSectionInfo info = {};
		const size_t infoOffset = offset + sizeof(header);
		std::memcpy(&info, bytes.data() + infoOffset, sizeof(info));
		if (info.dataLength < 0) {
			if (outError != nullptr) {
				*outError = "encrypt_source_section_length_invalid";
			}
			return false;
		}

		const size_t sectionLength =
			sizeof(RawSectionHeader) +
			sizeof(RawSectionInfo) +
			static_cast<size_t>(info.dataLength);
		if (bytes.size() - offset < sectionLength) {
			if (outError != nullptr) {
				*outError = "encrypt_source_section_body_truncated";
			}
			return false;
		}

		info.dataLength ^= 1;
		std::memcpy(bytes.data() + infoOffset, &info, sizeof(info));
		offset += sectionLength;
	}

	return true;
}

bool DecodeEncryptedSourceBytes(
	const std::vector<std::uint8_t>& inputBytes,
	const ReadOptions& readOptions,
	std::vector<std::uint8_t>& outBytes,
	std::string* outError)
{
	EncryptedSourceInfo encryptedInfo;
	if (!ParseEncryptedSourceInfo(inputBytes, encryptedInfo, outError)) {
		return false;
	}
	if (!encryptedInfo.encrypted) {
		outBytes = inputBytes;
		return true;
	}

	if (readOptions.password.empty()) {
		if (outError != nullptr) {
			*outError = encryptedInfo.passwordHint.empty()
				? "encrypted_source_password_required"
				: ("encrypted_source_password_required: " + encryptedInfo.passwordHint);
		}
		return false;
	}

	std::vector<std::uint8_t> secretId;
	std::vector<std::uint8_t> iv;
	if (!BuildEncryptedSecretId(readOptions.password, encryptedInfo.cryptEc, secretId, iv, outError)) {
		return false;
	}

	std::vector<std::uint8_t> decryptedBytes = inputBytes;
	if (encryptedInfo.cryptEc) {
		ApplyEcTransform(decryptedBytes, encryptedInfo.overtLength, secretId, iv);
	}
	else {
		ApplyEStdTransform(decryptedBytes, encryptedInfo.overtLength, secretId, iv);
	}

	const size_t secretOffset = encryptedInfo.overtLength;
	if (decryptedBytes.size() < secretOffset + kEncryptedSecretIdLength + sizeof(std::uint32_t) * 2) {
		if (outError != nullptr) {
			*outError = "encrypted_source_body_too_small";
		}
		return false;
	}
	if (!std::equal(secretId.begin(), secretId.end(), decryptedBytes.begin() + static_cast<std::ptrdiff_t>(secretOffset))) {
		if (outError != nullptr) {
			*outError = "encrypted_source_password_invalid";
		}
		return false;
	}

	outBytes.assign(
		decryptedBytes.begin() + static_cast<std::ptrdiff_t>(secretOffset + kEncryptedSecretIdLength),
		decryptedBytes.end());
	if (encryptedInfo.cryptEc && !NormalizeEcDecryptedModuleBytes(outBytes, outError)) {
		return false;
	}
	if (outBytes.size() < sizeof(std::uint32_t) * 2 ||
		ReadLeU32(outBytes.data()) != kMagicFileHeader1 ||
		ReadLeU32(outBytes.data() + sizeof(std::uint32_t)) != kMagicFileHeader2) {
		if (outError != nullptr) {
			*outError = "encrypted_source_body_header_invalid";
		}
		return false;
	}
	return true;
}

bool ReadModuleBytesWithReadOptions(
	const std::string& modulePath,
	const ReadOptions& readOptions,
	std::vector<std::uint8_t>& outBytes,
	std::string* outError)
{
	std::vector<std::uint8_t> inputBytes;
	if (!ReadFileBytes(modulePath, inputBytes)) {
		if (outError != nullptr) {
			*outError = "read_module_file_failed: " + modulePath;
		}
		return false;
	}
	return DecodeEncryptedSourceBytes(inputBytes, readOptions, outBytes, outError);
}

struct UserInfoSection {
	std::string programName;
	std::string programComment;
	std::string author;
	std::string zipCode;
	std::string address;
	std::string phone;
	std::string fax;
	std::string email;
	std::string homePage;
	std::string other;
	std::int32_t version1 = 0;
	std::int32_t version2 = 0;
};

struct BlockHeader {
	std::int32_t dwId = 0;
	std::int32_t dwUnk = 0;
};

struct VariableInfo {
	std::int32_t marker = 0;
	std::int32_t offset = 0;
	std::int32_t length = 0;
	std::int32_t dataType = 0;
	std::int16_t attr = 0;
	std::uint8_t arrayDimensions = 0;
	std::vector<std::int32_t> arrayBounds;
	std::string name;
	std::string comment;
};

struct CodePageInfo {
	BlockHeader header;
	std::int32_t unk1 = 0;
	std::int32_t baseClass = 0;
	std::string name;
	std::string comment;
	std::vector<std::int32_t> functionIds;
	std::vector<VariableInfo> pageVars;
};

struct FunctionInfo {
	BlockHeader header;
	std::int32_t ownerClass = 0;
	std::int32_t attr = 0;
	std::int32_t returnType = 0;
	std::string name;
	std::string comment;
	std::vector<VariableInfo> locals;
	std::vector<VariableInfo> params;
	std::vector<std::uint8_t> lineOffset;
	std::vector<std::uint8_t> blockOffset;
	std::vector<std::uint8_t> methodReference;
	std::vector<std::uint8_t> variableReference;
	std::vector<std::uint8_t> constantReference;
	std::vector<std::uint8_t> expressionData;
};

struct DataTypeInfo {
	// 在显示名称消歧之前保存模块声明名。
	std::string originalName;
	BlockHeader header;
	std::int32_t attr = 0;
	std::string name;
	std::string comment;
	std::vector<VariableInfo> members;
};

struct DllInfo {
	BlockHeader header;
	std::int32_t attr = 0;
	std::int32_t returnType = 0;
	std::string name;
	std::string comment;
	std::string fileName;
	std::string commandName;
	std::vector<VariableInfo> params;
};

struct ProgramHeaderInfo {
	std::int32_t versionFlag1 = 0;
	std::int32_t unk1 = 0;
	std::vector<std::uint8_t> unk2_1;
	std::vector<std::uint8_t> unk2_2;
	std::vector<std::uint8_t> unk2_3;
	std::vector<std::string> supportLibraryInfo;
	std::int32_t flag1 = 0;
	std::int32_t flag2 = 0;
	std::vector<std::uint8_t> unk3Op;
	std::vector<std::uint8_t> icon;
	std::string debugCommandLine;
};

struct ProgramSection {
	ProgramHeaderInfo header;
	std::vector<CodePageInfo> codePages;
	std::vector<FunctionInfo> functions;
	std::vector<VariableInfo> globals;
	std::vector<DataTypeInfo> dataTypes;
	std::vector<DllInfo> dlls;
};

struct ClassPublicityInfo {
	std::int32_t classId = 0;
	std::int32_t flags = 0;
};

struct IndexedEventInfo {
	std::int32_t formId = 0;
	std::int32_t unitId = 0;
	std::int32_t eventId = 0;
	std::int32_t methodId = 0;
};

struct FormInfo {
	BlockHeader header;
	std::int32_t unknown1 = 0;
	std::int32_t unknown2 = 0;
	std::string name;
	std::string comment;
	struct ElementInfo {
		std::int32_t id = 0;
		std::int32_t dataType = 0;
		bool isMenu = false;
		std::string name;
		bool visible = true;
		bool disable = false;

		std::string comment;
		std::int32_t cWndAddress = 0;
		std::int32_t left = 0;
		std::int32_t top = 0;
		std::int32_t width = 0;
		std::int32_t height = 0;
		std::int32_t unknownBeforeParent = 0;
		std::int32_t parent = 0;
		std::vector<std::int32_t> children;
		std::vector<std::uint8_t> cursor;
		std::string tag;
		std::int32_t unknownBeforeVisible = 0;
		bool tabStop = true;
		bool locked = false;
		std::int32_t tabIndex = 0;
		std::vector<std::pair<std::int32_t, std::int32_t>> events;
		std::vector<std::uint8_t> extensionData;

		std::int32_t hotKey = 0;
		std::int32_t level = 0;
		bool selected = false;
		std::string text;
		std::int32_t clickEvent = 0;
	};
	std::vector<ElementInfo> elements;
};

struct ConstantInfo {
	std::int32_t marker = 0;
	std::int32_t offset = 0;
	std::int32_t length = 0;
	std::int16_t attr = 0;
	std::uint32_t pageType = 0;
	std::string name;
	std::string comment;
	std::string valueText;
	bool longText = false;
	size_t textByteLength = 0;
	std::vector<std::uint8_t> rawData;
};

struct ResourceSection {
	std::vector<FormInfo> forms;
	std::vector<ConstantInfo> constants;
	std::int32_t reserve = 0;
};

struct FolderInfo {
	std::int32_t key = 0;
	bool expand = true;
	std::int32_t parentKey = 0;
	std::string name;
	std::vector<std::int32_t> children;
};

struct FolderSectionInfo {
	std::int32_t allocatedKey = 0;
	std::vector<FolderInfo> folders;
};

struct RemovedDefinedItemInfo {
	std::int32_t id = 0;
	std::string name;
};

struct LosableSectionInfo {
	std::string outFile;
	std::vector<RemovedDefinedItemInfo> removedDefinedItems;
	std::vector<std::uint8_t> tailBytes;
};


struct ModuleSections {
	bool hasSystemInfo = false;
	bool hasUserInfo = false;
	bool hasProgram = false;
	bool hasResources = false;
	bool hasEventIndices = false;
	bool hasClassPublicity = false;
	bool hasFolders = false;
	bool hasLosable = false;
	ProjectSystemInfo systemInfo = {};
	UserInfoSection userInfo;
	ProgramSection program;
	ResourceSection resources;
	std::vector<IndexedEventInfo> eventIndices;
	std::vector<ClassPublicityInfo> classPublicities;
	FolderSectionInfo folders;
	LosableSectionInfo losable;
	std::vector<std::uint8_t> ecomSectionBytes;
};

std::string FormatNumberLiteral(double value);
std::string FormatDateLiteral(double value);

struct EComDependencyRecord {
	struct DefinedIdRange {
		std::int32_t start = 0;
		std::int32_t count = 0;
	};

	std::int32_t infoVersion = 0;
	std::int32_t fileSize = 0;
	std::int64_t fileTime = 0;
	std::string name;
	std::string path;
	bool reExport = false;
	std::vector<DefinedIdRange> definedIds;
};

bool ReadFileBytes(const std::string& path, std::vector<std::uint8_t>& outBytes)
{
	outBytes.clear();
	std::ifstream in(Utf8PathToPath(path), std::ios::binary);
	if (!in.is_open()) {
		return false;
	}

	in.seekg(0, std::ios::end);
	const std::streamoff size = in.tellg();
	if (size < 0) {
		return false;
	}
	in.seekg(0, std::ios::beg);

	outBytes.resize(static_cast<size_t>(size));
	in.read(reinterpret_cast<char*>(outBytes.data()), size);
	return in.good() || static_cast<size_t>(in.gcount()) == outBytes.size();
}

std::string TrimAsciiCopy(std::string text)
{
	size_t begin = 0;
	while (begin < text.size()) {
		if (static_cast<unsigned char>(text[begin]) > 0x20) {
			break;
		}
		++begin;
	}

	size_t end = text.size();
	while (end > begin) {
		if (static_cast<unsigned char>(text[end - 1]) > 0x20) {
			break;
		}
		--end;
	}
	return text.substr(begin, end - begin);
}

std::string RemoveTrailingNulls(std::string text)
{
	while (!text.empty() && text.back() == '\0') {
		text.pop_back();
	}
	return text;
}

bool StartsWith(const std::string_view text, const std::string_view prefix)
{
	return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

std::string BytesToLocalText(const std::vector<std::uint8_t>& bytes)
{
	if (bytes.empty()) {
		return std::string();
	}
	return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::string JoinStrings(const std::vector<std::string>& parts, const char* separator)
{
	std::string out;
	for (const auto& part : parts) {
		if (part.empty()) {
			continue;
		}
		if (!out.empty()) {
			out += separator;
		}
		out += part;
	}
	return out;
}

std::vector<std::string> SplitNormalizedLines(const std::string& text)
{
	std::vector<std::string> lines;
	std::string current;
	for (const char ch : text) {
		if (ch == '\r') {
			continue;
		}
		if (ch == '\n') {
			lines.push_back(TrimAsciiCopy(current));
			current.clear();
			continue;
		}
		current.push_back(ch);
	}
	lines.push_back(TrimAsciiCopy(current));
	return lines;
}

std::vector<std::string> NormalizeModuleCommentLines(const std::string& rawComment, const std::string& fallback)
{
	std::vector<std::string> lines = SplitNormalizedLines(rawComment);
	lines.erase(
		std::remove_if(
			lines.begin(),
			lines.end(),
			[](const std::string& item) { return TrimAsciiCopy(item).empty(); }),
		lines.end());
	if (lines.empty()) {
		return { fallback };
	}

	bool sawRemarkMarker = false;
	std::vector<std::string> remarkLines;
	for (const auto& item : lines) {
		const std::string trimmed = TrimAsciiCopy(item);
		if (trimmed == "@备注:" || trimmed == "备注:") {
			sawRemarkMarker = true;
			remarkLines.clear();
			continue;
		}
		if (sawRemarkMarker) {
			remarkLines.push_back(trimmed);
		}
	}
	if (!remarkLines.empty()) {
		return remarkLines;
	}
	return lines;
}

std::string Quote(const std::string& text)
{
	return "\"" + text + "\"";
}

constexpr const char* kTextLiteralLeftQuote = "“";
constexpr const char* kTextLiteralRightQuote = "”";
constexpr const char* kEscapedTextLiteralPrefix = "#e2txt_text#";
constexpr const char* kEscapedLongTextLiteralPrefix = "#e2txt_long_text#";
constexpr const char* kEscapedBodyLinePrefix = "#e2txt_body_line#";

std::string BuildIndent(int level);

bool StartsWithText(const std::string& text, const std::string& prefix)
{
	return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

bool EndsWithText(const std::string& text, const std::string& suffix)
{
	return text.size() >= suffix.size() &&
		text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string StripWrappedText(const std::string& text, const std::string& left, const std::string& right)
{
	if (!StartsWithText(text, left) || !EndsWithText(text, right) || text.size() < left.size() + right.size()) {
		return text;
	}
	return text.substr(left.size(), text.size() - left.size() - right.size());
}

using source_text::EncodeLiteral;

std::string BuildDumpTextLiteral(const std::string& text, bool longText)
{
	return EncodeLiteral(text, longText);
}

// 旧版 IDE 会把含真实换行的文本表达式保存在未解析语句中。
// 将文本内容转为标准转义字面量，使其仍能进入语义解析。
std::string NormalizeUnexaminedTextLiterals(const std::string& code)
{
	std::string result;
	size_t offset = 0;
	while (offset < code.size()) {
		const size_t begin = code.find(kTextLiteralLeftQuote, offset);
		if (begin == std::string::npos) { result += code.substr(offset); break; }
		const size_t content = begin + std::strlen(kTextLiteralLeftQuote);
		const size_t end = code.find(kTextLiteralRightQuote, content);
		if (end == std::string::npos) { result += code.substr(offset); break; }
		result += code.substr(offset, begin - offset);
		result += BuildDumpTextLiteral(code.substr(content, end - content), false);
		offset = end + std::strlen(kTextLiteralRightQuote);
	}
	return result;
}

bool NeedsEscapedBodyLine(const std::string& text)
{
	const std::string maskedPrefix = std::string("' ") + kEscapedBodyLinePrefix;
	if (StartsWithText(text, kEscapedBodyLinePrefix) || StartsWithText(text, maskedPrefix)) {
		return true;
	}
	for (const unsigned char ch : text) {
		if (ch == '\r' || ch == '\n' || (ch < 0x20 && ch != '\t')) {
			return true;
		}
	}
	return false;
}

void AppendRenderedBodyLine(std::vector<std::string>& outLines, const int indent, const std::string& body)
{
	if (body.empty()) {
		outLines.emplace_back();
		return;
	}

	const std::string indentText = BuildIndent(indent);
	if (!NeedsEscapedBodyLine(body)) {
		outLines.push_back(indentText + body);
		return;
	}

	if (StartsWithText(body, "' ")) {
		outLines.push_back(
			indentText +
			"' " +
			kEscapedBodyLinePrefix +
			BuildDumpTextLiteral(body.substr(2), false));
		return;
	}

	outLines.push_back(indentText + kEscapedBodyLinePrefix + BuildDumpTextLiteral(body, false));
}

std::string QuoteIfNotEmpty(const std::string& text)
{
	return text.empty() ? std::string() : Quote(text);
}

std::string BuildDefinitionLine(
	const std::string& type,
	const std::vector<std::string>& rawItems,
	int indent = 0)
{
	std::ostringstream stream;
	for (int i = 0; i < indent; ++i) {
		stream << "    ";
	}
	stream << "." << type;

	size_t count = rawItems.size();
	while (count > 0 && rawItems[count - 1].empty()) {
		--count;
	}
	if (count == 0) {
		return stream.str();
	}

	stream << " ";
	for (size_t i = 0; i < count; ++i) {
		if (i != 0) {
			stream << ", ";
		}
		stream << rawItems[i];
	}
	return stream.str();
}

std::string BuildDefinitionLineWithMinimumFieldCount(
	const std::string& type,
	const std::vector<std::string>& rawItems,
	const size_t minimumFieldCount,
	int indent = 0)
{
	std::ostringstream stream;
	for (int i = 0; i < indent; ++i) {
		stream << "    ";
	}
	stream << "." << type;

	size_t count = rawItems.size();
	while (count > minimumFieldCount && rawItems[count - 1].empty()) {
		--count;
	}
	if (count == 0) {
		return stream.str();
	}

	stream << " ";
	for (size_t i = 0; i < count; ++i) {
		if (i != 0) {
			stream << ",";
			if (!rawItems[i].empty() || i + 1 < count) {
				stream << " ";
			}
		}
		stream << rawItems[i];
	}
	return stream.str();
}

// 原生声明备注的首行属于最后一列，后续行独立输出；空首行不制造空备注列。
std::string BuildCommentedDefinitionLine(
	const std::string& type,
	std::vector<std::string> fields,
	const size_t minimumFieldCount = 0)
{
	std::string continuation;
	if (!fields.empty()) {
		const size_t newline = fields.back().find_first_of("\r\n");
		if (newline != std::string::npos) {
			continuation = fields.back().substr(newline);
			fields.back().resize(newline);
		}
	}
	return (minimumFieldCount == 0
		? BuildDefinitionLine(type, fields)
		: BuildDefinitionLineWithMinimumFieldCount(type, fields, minimumFieldCount)) + continuation;
}

bool IsTxt2EPlaceholderStruct(const DataTypeInfo& item)
{
	return TrimAsciiCopy(item.comment) == "txt2e placeholder" && item.members.empty();
}

std::uint32_t GetHighType(std::uint32_t value)
{
	return (value & 0xF0000000u) >> 28;
}

std::vector<std::string> SplitByCarriageLines(const std::string& text)
{
	std::vector<std::string> parts;
	std::string current;
	for (const char ch : text) {
		if (ch == '\r' || ch == '\n') {
			if (!current.empty()) {
				parts.push_back(current);
				current.clear();
			}
			continue;
		}
		current.push_back(ch);
	}
	if (!current.empty()) {
		parts.push_back(current);
	}
	return parts;
}

std::string GetFirstSupportLibraryToken(const std::string& rawText)
{
	const auto parts = SplitByCarriageLines(rawText);
	return parts.empty() ? TrimAsciiCopy(rawText) : TrimAsciiCopy(parts.front());
}

std::vector<std::string> SplitSupportLibraryTokens(const std::string& rawText)
{
	std::vector<std::string> parts = SplitByCarriageLines(rawText);
	for (auto& part : parts) {
		part = TrimAsciiCopy(std::move(part));
	}
	parts.erase(
		std::remove_if(parts.begin(), parts.end(), [](const std::string& value) { return value.empty(); }),
		parts.end());
	return parts;
}

void TraceLine(const std::string& text)
{
	std::ofstream out("e2txt_trace.log", std::ios::app | std::ios::binary);
	if (!out.is_open()) {
		return;
	}
	out << text << "\r\n";
}

class ByteReader {
public:
	explicit ByteReader(const std::vector<std::uint8_t>& bytes)
		: m_bytes(bytes)
	{
	}

	size_t position() const
	{
		return m_pos;
	}

	bool eof() const
	{
		return m_pos >= m_bytes.size();
	}

	const std::vector<std::uint8_t>& bytes() const
	{
		return m_bytes;
	}

	bool ReadU8(std::uint8_t& value)
	{
		if (m_pos + sizeof(value) > m_bytes.size()) {
			return false;
		}
		value = m_bytes[m_pos];
		++m_pos;
		return true;
	}

	bool ReadI16(std::int16_t& value)
	{
		if (m_pos + sizeof(value) > m_bytes.size()) {
			return false;
		}
		std::memcpy(&value, m_bytes.data() + m_pos, sizeof(value));
		m_pos += sizeof(value);
		return true;
	}

	bool ReadI32(std::int32_t& value)
	{
		if (m_pos + sizeof(value) > m_bytes.size()) {
			return false;
		}
		std::memcpy(&value, m_bytes.data() + m_pos, sizeof(value));
		m_pos += sizeof(value);
		return true;
	}

	bool ReadI64(std::int64_t& value)
	{
		if (m_pos + sizeof(value) > m_bytes.size()) {
			return false;
		}
		std::memcpy(&value, m_bytes.data() + m_pos, sizeof(value));
		m_pos += sizeof(value);
		return true;
	}

	bool ReadU32(std::uint32_t& value)
	{
		if (m_pos + sizeof(value) > m_bytes.size()) {
			return false;
		}
		std::memcpy(&value, m_bytes.data() + m_pos, sizeof(value));
		m_pos += sizeof(value);
		return true;
	}

	bool ReadDouble(double& value)
	{
		if (m_pos + sizeof(value) > m_bytes.size()) {
			return false;
		}
		std::memcpy(&value, m_bytes.data() + m_pos, sizeof(value));
		m_pos += sizeof(value);
		return true;
	}

	bool ReadBool(bool& value)
	{
		std::int16_t raw = 0;
		if (!ReadI16(raw)) {
			return false;
		}
		value = raw != 0;
		return true;
	}

	bool ReadRaw(size_t size, std::vector<std::uint8_t>& out)
	{
		if (m_pos + size > m_bytes.size()) {
			return false;
		}
		out.assign(
			m_bytes.begin() + static_cast<std::ptrdiff_t>(m_pos),
			m_bytes.begin() + static_cast<std::ptrdiff_t>(m_pos + size));
		m_pos += size;
		return true;
	}

	bool Skip(size_t size)
	{
		if (m_pos + size > m_bytes.size()) {
			return false;
		}
		m_pos += size;
		return true;
	}

	bool SetPosition(size_t pos)
	{
		if (pos > m_bytes.size()) {
			return false;
		}
		m_pos = pos;
		return true;
	}

	bool PeekU8(std::uint8_t& value) const
	{
		if (m_pos + sizeof(value) > m_bytes.size()) {
			return false;
		}
		value = m_bytes[m_pos];
		return true;
	}

	bool ReadDynamicBytes(std::vector<std::uint8_t>& out)
	{
		std::int32_t size = 0;
		if (!ReadI32(size) || size < 0) {
			return false;
		}
		return ReadRaw(static_cast<size_t>(size), out);
	}

	bool SkipDynamicBytes()
	{
		std::int32_t size = 0;
		if (!ReadI32(size) || size < 0) {
			return false;
		}
		return Skip(static_cast<size_t>(size));
	}

	bool ReadDynamicText(std::string& out)
	{
		std::vector<std::uint8_t> bytes;
		if (!ReadDynamicBytes(bytes)) {
			return false;
		}
		out = BytesToLocalText(bytes);
		return true;
	}

	bool ReadBStr(std::string& out, bool& isNull)
	{
		isNull = false;
		std::int32_t size = 0;
		if (!ReadI32(size) || size < 0) {
			return false;
		}
		if (size == 0) {
			out.clear();
			isNull = true;
			return true;
		}
		if (size < 1 || m_pos + static_cast<size_t>(size) > m_bytes.size()) {
			return false;
		}
		out.assign(reinterpret_cast<const char*>(m_bytes.data() + m_pos), static_cast<size_t>(size - 1));
		m_pos += static_cast<size_t>(size);
		return true;
	}

	bool ReadStandardText(std::string& out)
	{
		const size_t start = m_pos;
		while (m_pos < m_bytes.size() && m_bytes[m_pos] != 0) {
			++m_pos;
		}
		if (m_pos >= m_bytes.size()) {
			return false;
		}
		out.assign(reinterpret_cast<const char*>(m_bytes.data() + start), m_pos - start);
		++m_pos;
		return true;
	}

	bool ReadTextArray(std::vector<std::string>& out)
	{
		out.clear();
		std::int16_t count = 0;
		if (!ReadI16(count) || count < 0) {
			return false;
		}
		out.reserve(static_cast<size_t>(count));
		for (std::int16_t i = 0; i < count; ++i) {
			std::string item;
			if (!ReadDynamicText(item)) {
				return false;
			}
			out.push_back(std::move(item));
		}
		return true;
	}

private:
	const std::vector<std::uint8_t>& m_bytes;
	size_t m_pos = 0;
};

std::string BuildReaderHexContext(const ByteReader& reader, size_t centerPos)
{
	const auto& bytes = reader.bytes();
	if (bytes.empty()) {
		return std::string();
	}

	const size_t begin = centerPos > 8 ? centerPos - 8 : 0;
	const size_t end = (std::min)(bytes.size(), centerPos + 8);
	std::ostringstream stream;
	stream << std::hex << std::uppercase << std::setfill('0');
	for (size_t i = begin; i < end; ++i) {
		if (i != begin) {
			stream << ' ';
		}
		stream << std::setw(2) << static_cast<unsigned int>(bytes[i]);
	}
	return stream.str();
}

bool DecodeSectionName(const RawSectionInfo& info, std::string& outName)
{
	std::array<std::uint8_t, 30> nameBytes = {};
	std::memcpy(nameBytes.data(), info.name, nameBytes.size());

	if (!std::equal(std::begin(info.key), std::end(info.key), kSectionNameNoKey.begin())) {
		size_t keyIndex = 1;
		for (auto& ch : nameBytes) {
			ch = static_cast<std::uint8_t>(ch ^ info.key[(keyIndex % 4)]);
			++keyIndex;
		}
	}

	outName.assign(reinterpret_cast<const char*>(nameBytes.data()), nameBytes.size());
	outName = TrimAsciiCopy(RemoveTrailingNulls(std::move(outName)));
	return !outName.empty();
}

bool ReadBlockHeaders(ByteReader& reader, std::vector<BlockHeader>& outHeaders)
{
	outHeaders.clear();
	std::int32_t length = 0;
	if (!reader.ReadI32(length) || length < 0 || (length % 8) != 0) {
		return false;
	}

	const int count = length / 8;
	outHeaders.resize(static_cast<size_t>(count));
	for (int i = 0; i < count; ++i) {
		if (!reader.ReadI32(outHeaders[static_cast<size_t>(i)].dwId)) {
			return false;
		}
	}
	for (int i = 0; i < count; ++i) {
		if (!reader.ReadI32(outHeaders[static_cast<size_t>(i)].dwUnk)) {
			return false;
		}
	}
	return true;
}

bool ParseVariableList(std::int32_t count, const std::vector<std::uint8_t>& bytes, std::vector<VariableInfo>& outVars)
{
	outVars.clear();
	if (count < 0) {
		return false;
	}
	if (count == 0) {
		return true;
	}

	ByteReader reader(bytes);
	outVars.resize(static_cast<size_t>(count));
	for (std::int32_t i = 0; i < count; ++i) {
		if (!reader.ReadI32(outVars[static_cast<size_t>(i)].marker)) {
			return false;
		}
	}
	for (std::int32_t i = 0; i < count; ++i) {
		if (!reader.ReadI32(outVars[static_cast<size_t>(i)].offset)) {
			return false;
		}
	}

	const size_t bodyBase = reader.position();
	for (auto& item : outVars) {
		const size_t targetOffset = bodyBase + static_cast<size_t>(item.offset);
		if (targetOffset > bytes.size()) {
			return false;
		}

		ByteReader itemReader(bytes);
		if (!itemReader.Skip(targetOffset)) {
			return false;
		}
		if (!itemReader.ReadI32(item.length) ||
			!itemReader.ReadI32(item.dataType) ||
			!itemReader.ReadI16(item.attr) ||
			!itemReader.ReadU8(item.arrayDimensions)) {
			return false;
		}

		item.arrayBounds.resize(item.arrayDimensions);
		for (std::uint8_t i = 0; i < item.arrayDimensions; ++i) {
			if (!itemReader.ReadI32(item.arrayBounds[i])) {
				return false;
			}
		}

		if (!itemReader.ReadStandardText(item.name) ||
			!itemReader.ReadStandardText(item.comment)) {
			return false;
		}
	}

	return true;
}

bool ParseProgramHeader(ByteReader& reader, ProgramHeaderInfo& outHeader)
{
	if (!reader.ReadI32(outHeader.versionFlag1) ||
		!reader.ReadI32(outHeader.unk1) ||
		!reader.ReadDynamicBytes(outHeader.unk2_1) ||
		!reader.ReadDynamicBytes(outHeader.unk2_2) ||
		!reader.ReadDynamicBytes(outHeader.unk2_3) ||
		!reader.ReadTextArray(outHeader.supportLibraryInfo) ||
		!reader.ReadI32(outHeader.flag1) ||
		!reader.ReadI32(outHeader.flag2)) {
		return false;
	}

	if ((outHeader.flag1 & 0x1) != 0) {
		if (!reader.ReadRaw(16, outHeader.unk3Op)) {
			return false;
		}
	}

	return reader.ReadDynamicBytes(outHeader.icon) && reader.ReadDynamicText(outHeader.debugCommandLine);
}

bool ParseCodePage(ByteReader& reader, CodePageInfo& outPage)
{
	if (!reader.ReadI32(outPage.unk1) ||
		!reader.ReadI32(outPage.baseClass) ||
		!reader.ReadDynamicText(outPage.name) ||
		!reader.ReadDynamicText(outPage.comment)) {
		return false;
	}

	std::int32_t length = 0;
	if (!reader.ReadI32(length) || length < 0 || (length % 4) != 0) {
		return false;
	}

	const int count = length / 4;
	outPage.functionIds.resize(static_cast<size_t>(count));
	for (int i = 0; i < count; ++i) {
		if (!reader.ReadI32(outPage.functionIds[static_cast<size_t>(i)])) {
			return false;
		}
	}

	std::int32_t varCount = 0;
	std::vector<std::uint8_t> varBytes;
	return reader.ReadI32(varCount) &&
		reader.ReadDynamicBytes(varBytes) &&
		ParseVariableList(varCount, varBytes, outPage.pageVars);
}

bool ParseFunction(ByteReader& reader, FunctionInfo& outFunction)
{
	if (!reader.ReadI32(outFunction.ownerClass) ||
		!reader.ReadI32(outFunction.attr) ||
		!reader.ReadI32(outFunction.returnType) ||
		!reader.ReadDynamicText(outFunction.name) ||
		!reader.ReadDynamicText(outFunction.comment)) {
		return false;
	}

	std::int32_t localCount = 0;
	std::int32_t paramCount = 0;
	std::vector<std::uint8_t> localBytes;
	std::vector<std::uint8_t> paramBytes;
	if (!reader.ReadI32(localCount) ||
		!reader.ReadDynamicBytes(localBytes) ||
		!ParseVariableList(localCount, localBytes, outFunction.locals) ||
		!reader.ReadI32(paramCount) ||
		!reader.ReadDynamicBytes(paramBytes) ||
		!ParseVariableList(paramCount, paramBytes, outFunction.params)) {
		return false;
	}

	return reader.ReadDynamicBytes(outFunction.lineOffset) &&
		reader.ReadDynamicBytes(outFunction.blockOffset) &&
		reader.ReadDynamicBytes(outFunction.methodReference) &&
		reader.ReadDynamicBytes(outFunction.variableReference) &&
		reader.ReadDynamicBytes(outFunction.constantReference) &&
		reader.ReadDynamicBytes(outFunction.expressionData);
}

bool ParseDataType(ByteReader& reader, DataTypeInfo& outDataType)
{
	if (!reader.ReadI32(outDataType.attr) ||
		!reader.ReadDynamicText(outDataType.name) ||
		!reader.ReadDynamicText(outDataType.comment)) {
		return false;
	}

	std::int32_t memberCount = 0;
	std::vector<std::uint8_t> memberBytes;
	return reader.ReadI32(memberCount) &&
		reader.ReadDynamicBytes(memberBytes) &&
		ParseVariableList(memberCount, memberBytes, outDataType.members);
}

bool ParseDll(ByteReader& reader, DllInfo& outDll)
{
	if (!reader.ReadI32(outDll.attr) ||
		!reader.ReadI32(outDll.returnType) ||
		!reader.ReadDynamicText(outDll.name) ||
		!reader.ReadDynamicText(outDll.comment) ||
		!reader.ReadDynamicText(outDll.fileName) ||
		!reader.ReadDynamicText(outDll.commandName)) {
		return false;
	}

	std::int32_t paramCount = 0;
	std::vector<std::uint8_t> paramBytes;
	return reader.ReadI32(paramCount) &&
		reader.ReadDynamicBytes(paramBytes) &&
		ParseVariableList(paramCount, paramBytes, outDll.params);
}

// EC 可省略页面的方法索引，但函数记录仍保存所属程序集和完整方法体。
// 只补齐未在任何页面出现的方法；已有页面索引优先，不能把内联方法移回上游类。
void CompletePageFunctionLists(ProgramSection& program)
{
	std::unordered_map<std::int32_t, CodePageInfo*> owners;
	std::unordered_set<std::int32_t> listedMethods;
	for (auto& page : program.codePages) {
		const auto [entry, inserted] = owners.emplace(page.header.dwId, &page);
		if (!inserted) entry->second = nullptr; // 重复页面 ID 不足以确定唯一归属。
		listedMethods.insert(page.functionIds.begin(), page.functionIds.end());
	}
	for (const auto& method : program.functions) {
		if (listedMethods.contains(method.header.dwId)) continue;
		const auto owner = owners.find(method.ownerClass);
		if (owner == owners.end() || owner->second == nullptr) continue;
		owner->second->functionIds.push_back(method.header.dwId);
		listedMethods.insert(method.header.dwId);
	}
}

bool ParseProgramSection(const std::vector<std::uint8_t>& bytes, ProgramSection& outProgram)
{
	ByteReader reader(bytes);
	if (!ParseProgramHeader(reader, outProgram.header)) {
		return false;
	}

	std::vector<BlockHeader> headers;
	if (!ReadBlockHeaders(reader, headers)) {
		return false;
	}
	outProgram.codePages.resize(headers.size());
	for (size_t i = 0; i < headers.size(); ++i) {
		outProgram.codePages[i].header = headers[i];
		if (!ParseCodePage(reader, outProgram.codePages[i])) {
			return false;
		}
	}

	if (!ReadBlockHeaders(reader, headers)) {
		return false;
	}
	outProgram.functions.resize(headers.size());
	for (size_t i = 0; i < headers.size(); ++i) {
		outProgram.functions[i].header = headers[i];
		if (!ParseFunction(reader, outProgram.functions[i])) {
			return false;
		}
	}

	std::int32_t globalCount = 0;
	std::vector<std::uint8_t> globalBytes;
	if (!reader.ReadI32(globalCount) ||
		!reader.ReadDynamicBytes(globalBytes) ||
		!ParseVariableList(globalCount, globalBytes, outProgram.globals)) {
		return false;
	}

	if (!ReadBlockHeaders(reader, headers)) {
		return false;
	}
	outProgram.dataTypes.resize(headers.size());
	for (size_t i = 0; i < headers.size(); ++i) {
		outProgram.dataTypes[i].header = headers[i];
		if (!ParseDataType(reader, outProgram.dataTypes[i])) {
			return false;
		}
	}

	if (!ReadBlockHeaders(reader, headers)) {
		return false;
	}
	outProgram.dlls.resize(headers.size());
	for (size_t i = 0; i < headers.size(); ++i) {
		outProgram.dlls[i].header = headers[i];
		if (!ParseDll(reader, outProgram.dlls[i])) {
			return false;
		}
	}

	CompletePageFunctionLists(outProgram);
	return true;
}

bool ParseFormElements(ByteReader& reader, std::vector<FormInfo::ElementInfo>& outElements)
{
	outElements.clear();

	std::int32_t count = 0;
	std::int32_t size = 0;
	if (!reader.ReadI32(count) || !reader.ReadI32(size) || count < 0 || size < 0) {
		return false;
	}

	const size_t blockStart = reader.position();
	const size_t blockEnd = blockStart + static_cast<size_t>(size);
	if (blockEnd < blockStart || blockEnd > reader.bytes().size()) {
		return false;
	}

	std::vector<std::int32_t> ids(static_cast<size_t>(count));
	std::vector<std::int32_t> offsets(static_cast<size_t>(count));
	for (std::int32_t i = 0; i < count; ++i) {
		if (!reader.ReadI32(ids[static_cast<size_t>(i)])) {
			return false;
		}
	}
	for (std::int32_t i = 0; i < count; ++i) {
		if (!reader.ReadI32(offsets[static_cast<size_t>(i)])) {
			return false;
		}
	}

	const size_t payloadStart = reader.position();
	if (blockEnd < payloadStart) {
		return false;
	}

	const auto readInt32VectorWithLengthPrefix = [](ByteReader& itemReader, std::vector<std::int32_t>& outValues) -> bool {
		outValues.clear();
		std::int32_t valueCount = 0;
		if (!itemReader.ReadI32(valueCount) || valueCount < 0) {
			return false;
		}
		outValues.resize(static_cast<size_t>(valueCount));
		for (std::int32_t valueIndex = 0; valueIndex < valueCount; ++valueIndex) {
			if (!itemReader.ReadI32(outValues[static_cast<size_t>(valueIndex)])) {
				return false;
			}
		}
		return true;
	};

	const auto readByteVectorWithLengthPrefix = [](ByteReader& itemReader, std::vector<std::uint8_t>& outBytes) -> bool {
		std::int32_t byteCount = 0;
		if (!itemReader.ReadI32(byteCount) || byteCount < 0) {
			return false;
		}
		std::vector<std::uint8_t> bytes;
		if (!itemReader.ReadRaw(static_cast<size_t>(byteCount), bytes)) {
			return false;
		}
		outBytes = std::move(bytes);
		return true;
	};

	outElements.resize(static_cast<size_t>(count));
	for (std::int32_t i = 0; i < count; ++i) {
		const size_t index = static_cast<size_t>(i);
		const size_t itemPos = payloadStart + static_cast<size_t>(offsets[index]);
		if (itemPos + sizeof(std::int32_t) > blockEnd) {
			return false;
		}

		ByteReader itemReader(reader.bytes());
		if (!itemReader.SetPosition(itemPos)) {
			return false;
		}

		std::int32_t itemLength = 0;
		if (!itemReader.ReadI32(itemLength) || itemLength < 4) {
			return false;
		}
		const size_t itemEnd = itemPos + sizeof(std::int32_t) + static_cast<size_t>(itemLength);
		if (itemEnd > blockEnd) {
			return false;
		}

		auto& element = outElements[index];
		element.id = ids[index];
		if (!itemReader.ReadI32(element.dataType)) {
			return false;
		}
		element.isMenu = element.dataType == 65539;

		std::vector<std::uint8_t> ignoredBytes;
		if (!itemReader.ReadRaw(20, ignoredBytes) || !itemReader.ReadStandardText(element.name)) {
			return false;
		}

		if (element.isMenu) {
			std::string unusedComment;
			std::int32_t showStatus = 0;
			if (!itemReader.ReadStandardText(unusedComment) ||
				!itemReader.ReadI32(element.hotKey) ||
				!itemReader.ReadI32(element.level) ||
				!itemReader.ReadI32(showStatus) ||
				!itemReader.ReadStandardText(element.text) ||
				!itemReader.ReadI32(element.clickEvent)) {
				return false;
			}

			element.visible = (showStatus & 0x1) == 0;
			element.disable = (showStatus & 0x2) != 0;
			element.selected = (showStatus & 0x4) != 0;
		}
		else {
			std::int32_t showStatus = 0;
			std::int32_t eventCount = 0;
			if (!itemReader.ReadStandardText(element.comment) ||
				!itemReader.ReadI32(element.cWndAddress) ||
				!itemReader.ReadI32(element.left) ||
				!itemReader.ReadI32(element.top) ||
				!itemReader.ReadI32(element.width) ||
				!itemReader.ReadI32(element.height) ||
				!itemReader.ReadI32(element.unknownBeforeParent) ||
				!itemReader.ReadI32(element.parent) ||
				!readInt32VectorWithLengthPrefix(itemReader, element.children) ||
				!readByteVectorWithLengthPrefix(itemReader, element.cursor) ||
				!itemReader.ReadStandardText(element.tag) ||
				!itemReader.ReadI32(element.unknownBeforeVisible) ||
				!itemReader.ReadI32(showStatus) ||
				!itemReader.ReadI32(element.tabIndex) ||
				!itemReader.ReadI32(eventCount) ||
				eventCount < 0) {
				return false;
			}

			element.visible = (showStatus & 0x1) != 0;
			element.disable = (showStatus & 0x2) != 0;
			element.tabStop = (showStatus & 0x4) != 0;
			element.locked = (showStatus & 0x10) != 0;

			element.events.clear();
			element.events.reserve(static_cast<size_t>(eventCount));
			for (std::int32_t eventIndex = 0; eventIndex < eventCount; ++eventIndex) {
				std::int32_t eventKey = 0;
				std::int32_t eventValue = 0;
				if (!itemReader.ReadI32(eventKey) || !itemReader.ReadI32(eventValue)) {
					return false;
				}
				element.events.emplace_back(eventKey, eventValue);
			}

			if (!itemReader.ReadRaw(20, ignoredBytes)) {
				return false;
			}

			const size_t remaining = itemEnd >= itemReader.position() ? (itemEnd - itemReader.position()) : 0;
			if (!itemReader.ReadRaw(remaining, element.extensionData)) {
				return false;
			}
		}
	}

	return reader.SetPosition(blockEnd);
}

bool ParseForm(ByteReader& reader, FormInfo& outForm)
{
	return reader.ReadI32(outForm.unknown1) &&
		reader.ReadI32(outForm.unknown2) &&
		reader.ReadDynamicText(outForm.name) &&
		reader.ReadDynamicText(outForm.comment) &&
		ParseFormElements(reader, outForm.elements);
}

bool ParseConstants(std::int32_t count, const std::vector<std::uint8_t>& bytes, std::vector<ConstantInfo>& outConstants)
{
	outConstants.clear();
	if (count < 0) {
		return false;
	}
	if (count == 0) {
		return true;
	}

	ByteReader reader(bytes);
	outConstants.resize(static_cast<size_t>(count));
	for (std::int32_t i = 0; i < count; ++i) {
		if (!reader.ReadI32(outConstants[static_cast<size_t>(i)].marker)) {
			return false;
		}
	}
	for (std::int32_t i = 0; i < count; ++i) {
		if (!reader.ReadI32(outConstants[static_cast<size_t>(i)].offset)) {
			return false;
		}
	}

	const size_t bodyBase = reader.position();
	for (auto& item : outConstants) {
		const size_t targetOffset = bodyBase + static_cast<size_t>(item.offset);
		if (targetOffset > bytes.size()) {
			return false;
		}

		ByteReader itemReader(bytes);
		if (!itemReader.Skip(targetOffset) ||
			!itemReader.ReadI32(item.length) ||
			!itemReader.ReadI16(item.attr) ||
			!itemReader.ReadStandardText(item.name) ||
			!itemReader.ReadStandardText(item.comment)) {
			return false;
		}

		item.pageType = GetHighType(static_cast<std::uint32_t>(item.marker));
		if (item.pageType == kConstPageValue) {
			std::uint8_t valueType = 0;
			if (!itemReader.ReadU8(valueType)) {
				return false;
			}
			item.longText = (item.attr & kConstAttrLongText) != 0;
			switch (valueType) {
			case kConstTypeEmpty:
				item.valueText.clear();
				break;
			case kConstTypeNumber: {
				double value = 0.0;
				if (!itemReader.ReadDouble(value)) {
					return false;
				}
				item.valueText = FormatNumberLiteral(value);
				break;
			}
			case kConstTypeBool: {
				std::int16_t value = 0;
				if (!itemReader.ReadI16(value)) {
					return false;
				}
				item.valueText = value != 0 ? "真" : "假";
				break;
			}
			case kConstTypeDate: {
				double value = 0.0;
				if (!itemReader.ReadDouble(value)) {
					return false;
				}
				item.valueText = FormatDateLiteral(value);
				break;
			}
			case kConstTypeText: {
				bool isNull = false;
				std::string rawText;
				if (!itemReader.ReadBStr(rawText, isNull)) {
					return false;
				}
				item.textByteLength = rawText.size();
				if (isNull) {
					item.valueText.clear();
				}
				else {
					item.valueText = "“" + rawText + "”";
				}
				break;
			}
			default:
				item.valueText = "<未知常量>";
				break;
			}
		}
		else if (item.pageType == kConstPageImage) {
			item.valueText = "<图片>";
			if (!itemReader.ReadDynamicBytes(item.rawData)) {
				return false;
			}
		}
		else if (item.pageType == kConstPageSound) {
			item.valueText = "<声音>";
			if (!itemReader.ReadDynamicBytes(item.rawData)) {
				return false;
			}
		}
		else {
			item.valueText = "<未知资源>";
		}
	}

	return true;
}

bool ParseResourceSection(const std::vector<std::uint8_t>& bytes, ResourceSection& outResource)
{
	ByteReader reader(bytes);
	std::vector<BlockHeader> headers;
	if (!ReadBlockHeaders(reader, headers)) {
		return false;
	}

	outResource.forms.resize(headers.size());
	for (size_t i = 0; i < headers.size(); ++i) {
		outResource.forms[i].header = headers[i];
		if (!ParseForm(reader, outResource.forms[i])) {
			return false;
		}
	}

	std::int32_t constCount = 0;
	std::vector<std::uint8_t> constBytes;
	return reader.ReadI32(constCount) &&
		reader.ReadDynamicBytes(constBytes) &&
		ParseConstants(constCount, constBytes, outResource.constants) &&
		reader.ReadI32(outResource.reserve);
}

bool ParseClassPublicitySection(const std::vector<std::uint8_t>& bytes, std::vector<ClassPublicityInfo>& outItems)
{
	outItems.clear();
	if ((bytes.size() % 8u) != 0u) {
		return false;
	}

	ByteReader reader(bytes);
	while (!reader.eof()) {
		ClassPublicityInfo item;
		if (!reader.ReadI32(item.classId) || !reader.ReadI32(item.flags)) {
			return false;
		}
		outItems.push_back(item);
	}
	return true;
}

bool ParseEventIndicesSection(const std::vector<std::uint8_t>& bytes, std::vector<IndexedEventInfo>& outItems)
{
	outItems.clear();
	if ((bytes.size() % 16u) != 0u) {
		return false;
	}

	ByteReader reader(bytes);
	while (!reader.eof()) {
		IndexedEventInfo item;
		if (!reader.ReadI32(item.formId) ||
			!reader.ReadI32(item.unitId) ||
			!reader.ReadI32(item.eventId) ||
			!reader.ReadI32(item.methodId)) {
			return false;
		}
		outItems.push_back(item);
	}
	return true;
}

bool ParseFolderSection(const std::vector<std::uint8_t>& bytes, FolderSectionInfo& outFolders)
{
	outFolders = {};
	ByteReader reader(bytes);
	if (!reader.ReadI32(outFolders.allocatedKey)) {
		return false;
	}

	while (!reader.eof()) {
		FolderInfo folder;
		std::int32_t expandValue = 0;
		std::int32_t childByteLength = 0;
		if (!reader.ReadI32(expandValue) ||
			!reader.ReadI32(folder.key) ||
			!reader.ReadI32(folder.parentKey) ||
			!reader.ReadDynamicText(folder.name) ||
			!reader.ReadI32(childByteLength) ||
			childByteLength < 0 ||
			(childByteLength % 4) != 0) {
			return false;
		}

		folder.expand = expandValue != 0;
		const std::int32_t childCount = childByteLength / 4;
		folder.children.resize(static_cast<size_t>(childCount));
		for (std::int32_t childIndex = 0; childIndex < childCount; ++childIndex) {
			if (!reader.ReadI32(folder.children[static_cast<size_t>(childIndex)])) {
				return false;
			}
		}
		outFolders.folders.push_back(std::move(folder));
	}

	return true;
}

void ApplyEventIndicesToForms(ModuleSections& sections)
{
	if (!sections.hasResources || sections.eventIndices.empty()) {
		return;
	}

	for (const auto& item : sections.eventIndices) {
		auto formIt = std::find_if(
			sections.resources.forms.begin(),
			sections.resources.forms.end(),
			[&item](const FormInfo& form) { return form.header.dwId == item.formId; });
		if (formIt == sections.resources.forms.end()) {
			continue;
		}

		auto elementIt = std::find_if(
			formIt->elements.begin(),
			formIt->elements.end(),
			[&item](const FormInfo::ElementInfo& element) { return element.id == item.unitId; });
		if (elementIt == formIt->elements.end()) {
			continue;
		}

		if (elementIt->isMenu) {
			elementIt->clickEvent = item.methodId;
			continue;
		}

		// IDE 保存的辅助索引按控件和事件标识绑定；资源段可能残留重建前的子程序 ID。
		// 同一事件以辅助索引为准，不能把新旧 ID 当作两个独立事件导出。
		std::erase_if(elementIt->events, [&item](const auto& event) {
			return event.first == item.eventId;
		});
		elementIt->events.emplace_back(item.eventId, item.methodId);
	}
}

bool ParseUserInfoSection(const std::vector<std::uint8_t>& bytes, UserInfoSection& outUser)
{
	ByteReader reader(bytes);
	return reader.ReadDynamicText(outUser.programName) &&
		reader.ReadDynamicText(outUser.programComment) &&
		reader.ReadDynamicText(outUser.author) &&
		reader.ReadDynamicText(outUser.zipCode) &&
		reader.ReadDynamicText(outUser.address) &&
		reader.ReadDynamicText(outUser.phone) &&
		reader.ReadDynamicText(outUser.fax) &&
		reader.ReadDynamicText(outUser.email) &&
		reader.ReadDynamicText(outUser.homePage) &&
		reader.ReadDynamicText(outUser.other) &&
		reader.ReadI32(outUser.version1) &&
		reader.ReadI32(outUser.version2);
}

std::string ReadCStyleTextAt(
	const std::vector<std::uint8_t>& bytes,
	const size_t offset)
{
	if (offset >= bytes.size()) {
		return std::string();
	}

	size_t end = offset;
	while (end < bytes.size() && bytes[end] != 0) {
		++end;
	}
	return std::string(
		reinterpret_cast<const char*>(bytes.data() + static_cast<std::ptrdiff_t>(offset)),
		end - offset);
}

bool ParseRemovedDefinedItems(ByteReader& reader, std::vector<RemovedDefinedItemInfo>& outItems)
{
	outItems.clear();

	std::int32_t count = 0;
	std::int32_t size = 0;
	if (!reader.ReadI32(count) || !reader.ReadI32(size) || count < 0 || size < 0) {
		return false;
	}

	std::vector<std::uint8_t> payload;
	if (!reader.ReadRaw(static_cast<size_t>(size), payload)) {
		return false;
	}

	if (count == 0) {
		return payload.empty();
	}

	ByteReader payloadReader(payload);
	std::vector<std::int32_t> ids(static_cast<size_t>(count));
	std::vector<std::int32_t> nameCodes(static_cast<size_t>(count));
	std::vector<std::int32_t> offsets(static_cast<size_t>(count));
	for (int index = 0; index < count; ++index) {
		if (!payloadReader.ReadI32(ids[static_cast<size_t>(index)])) {
			return false;
		}
	}
	for (int index = 0; index < count; ++index) {
		if (!payloadReader.ReadI32(nameCodes[static_cast<size_t>(index)])) {
			return false;
		}
	}
	for (int index = 0; index < count; ++index) {
		if (!payloadReader.ReadI32(offsets[static_cast<size_t>(index)])) {
			return false;
		}
	}

	const size_t namesBase = payloadReader.position();
	outItems.reserve(static_cast<size_t>(count));
	for (int index = 0; index < count; ++index) {
		const std::int32_t rawOffset = offsets[static_cast<size_t>(index)];
		if (rawOffset < 0) {
			return false;
		}

		const size_t nameOffset = namesBase + static_cast<size_t>(rawOffset);
		if (nameOffset > payload.size()) {
			return false;
		}

		RemovedDefinedItemInfo item;
		item.id = ids[static_cast<size_t>(index)];
		item.name = ReadCStyleTextAt(payload, nameOffset);
		outItems.push_back(std::move(item));
	}

	return true;
}

bool ParseLosableSection(const std::vector<std::uint8_t>& bytes, LosableSectionInfo& outLosable)
{
	outLosable = {};

	ByteReader reader(bytes);
	if (!reader.ReadDynamicText(outLosable.outFile) ||
		!ParseRemovedDefinedItems(reader, outLosable.removedDefinedItems)) {
		return false;
	}

	return reader.ReadRaw(bytes.size() - reader.position(), outLosable.tailBytes);
}

bool ParseModuleSectionsFromBytes(
	const std::vector<std::uint8_t>& bytes,
	ModuleSections& outSections,
	std::string* outError)
{
	outSections = {};

	if (bytes.size() < sizeof(std::uint32_t) * 2) {
		if (outError != nullptr) {
			*outError = "module_file_too_small";
		}
		return false;
	}

	const std::uint32_t magic1 = *reinterpret_cast<const std::uint32_t*>(bytes.data());
	if (magic1 == kMagicEncryptedSource) {
		if (outError != nullptr) {
			*outError = "encrypted_source_not_supported";
		}
		return false;
	}

	ByteReader reader(bytes);
	std::uint32_t header1 = 0;
	std::uint32_t header2 = 0;
	if (!reader.ReadU32(header1) ||
		!reader.ReadU32(header2) ||
		header1 != kMagicFileHeader1 ||
		header2 != kMagicFileHeader2) {
		if (outError != nullptr) {
			*outError = "module_file_header_invalid";
		}
		return false;
	}

	while (!reader.eof()) {
		RawSectionHeader header = {};
		RawSectionInfo info = {};
		std::vector<std::uint8_t> sectionBytes;
		if (!reader.ReadRaw(sizeof(header), sectionBytes)) {
			break;
		}
		std::memcpy(&header, sectionBytes.data(), sizeof(header));
		if (header.magic != kMagicSection) {
			if (outError != nullptr) {
				*outError = "section_header_invalid";
			}
			return false;
		}

		if (!reader.ReadRaw(sizeof(info), sectionBytes)) {
			if (outError != nullptr) {
				*outError = "section_info_read_failed";
			}
			return false;
		}
		std::memcpy(&info, sectionBytes.data(), sizeof(info));
		if (info.dataLength < 0) {
			if (outError != nullptr) {
				*outError = "section_length_invalid";
			}
			return false;
		}

		std::string sectionName;
		if (!DecodeSectionName(info, sectionName)) {
			if (!reader.Skip(static_cast<size_t>(info.dataLength))) {
				return false;
			}
			continue;
		}

		if (!reader.ReadRaw(static_cast<size_t>(info.dataLength), sectionBytes)) {
			if (outError != nullptr) {
				*outError = "section_body_read_failed";
			}
			return false;
		}

		if (sectionName == "系统信息段") {
			if (!DecodeProjectSystemInfo(sectionBytes, outSections.systemInfo, outError)) {
				return false;
			}
			outSections.hasSystemInfo = true;
		}
		else if (sectionName == "用户信息段") {
			if (!ParseUserInfoSection(sectionBytes, outSections.userInfo)) {
				if (outError != nullptr) {
					*outError = "user_info_section_parse_failed";
				}
				return false;
			}
			outSections.hasUserInfo = true;
		}
		else if (sectionName == "程序段") {
			if (!ParseProgramSection(sectionBytes, outSections.program)) {
				if (outError != nullptr) {
					*outError = "program_section_parse_failed";
				}
				return false;
			}
			outSections.hasProgram = true;
		}
		else if (sectionName == "程序资源段") {
			if (!ParseResourceSection(sectionBytes, outSections.resources)) {
				if (outError != nullptr) {
					*outError = "resource_section_parse_failed";
				}
				return false;
			}
			outSections.hasResources = true;
		}
		else if (sectionName == "辅助信息段2") {
			if (!ParseClassPublicitySection(sectionBytes, outSections.classPublicities)) {
				if (outError != nullptr) {
					*outError = "class_publicity_section_parse_failed";
				}
				return false;
			}
			outSections.hasClassPublicity = true;
		}
		else if (sectionName == "辅助信息段1") {
			if (!ParseEventIndicesSection(sectionBytes, outSections.eventIndices)) {
				if (outError != nullptr) {
					*outError = "event_indices_section_parse_failed";
				}
				return false;
			}
			outSections.hasEventIndices = true;
		}
		else if (sectionName == "编辑过滤器信息段") {
			if (!ParseFolderSection(sectionBytes, outSections.folders)) {
				if (outError != nullptr) {
					*outError = "folder_section_parse_failed";
				}
				return false;
			}
			outSections.hasFolders = true;
		}
		else if (sectionName == "可丢失程序段") {
			if (!ParseLosableSection(sectionBytes, outSections.losable)) {
				if (outError != nullptr) {
					*outError = "losable_section_parse_failed";
				}
				return false;
			}
			outSections.hasLosable = true;
		}
		else if (sectionName == "易模块记录段") {
			outSections.ecomSectionBytes = std::move(sectionBytes);
		}
	}

	ApplyEventIndicesToForms(outSections);

	if (!outSections.hasProgram) {
		if (outError != nullptr) {
			*outError = "program_section_missing";
		}
		return false;
	}
	return true;
}

bool ParseModuleSections(const std::string& modulePath, ModuleSections& outSections, std::string* outError)
{
	std::vector<std::uint8_t> bytes;
	if (!ReadFileBytes(modulePath, bytes)) {
		if (outError != nullptr) {
			*outError = "read_module_file_failed: " + modulePath;
		}
		return false;
	}
	return ParseModuleSectionsFromBytes(bytes, outSections, outError);
}

bool CaptureNativeSectionSnapshotsInternal(
	const std::vector<std::uint8_t>& bytes,
	std::vector<NativeSectionSnapshot>& outSnapshots,
	std::string* outError)
{
	outSnapshots.clear();

	if (bytes.size() < sizeof(std::uint32_t) * 2) {
		if (outError != nullptr) {
			*outError = "module_file_too_small";
		}
		return false;
	}

	const std::uint32_t magic1 = *reinterpret_cast<const std::uint32_t*>(bytes.data());
	if (magic1 == kMagicEncryptedSource) {
		if (outError != nullptr) {
			*outError = "encrypted_source_not_supported";
		}
		return false;
	}

	ByteReader reader(bytes);
	std::uint32_t header1 = 0;
	std::uint32_t header2 = 0;
	if (!reader.ReadU32(header1) ||
		!reader.ReadU32(header2) ||
		header1 != kMagicFileHeader1 ||
		header2 != kMagicFileHeader2) {
		if (outError != nullptr) {
			*outError = "module_file_header_invalid";
		}
		return false;
	}

	while (!reader.eof()) {
		RawSectionHeader header = {};
		RawSectionInfo info = {};
		std::vector<std::uint8_t> blockBytes;
		if (!reader.ReadRaw(sizeof(header), blockBytes)) {
			break;
		}
		std::memcpy(&header, blockBytes.data(), sizeof(header));
		if (header.magic != kMagicSection) {
			if (outError != nullptr) {
				*outError = "section_header_invalid";
			}
			return false;
		}

		if (!reader.ReadRaw(sizeof(info), blockBytes)) {
			if (outError != nullptr) {
				*outError = "section_info_read_failed";
			}
			return false;
		}
		std::memcpy(&info, blockBytes.data(), sizeof(info));
		if (info.dataLength < 0) {
			if (outError != nullptr) {
				*outError = "section_length_invalid";
			}
			return false;
		}

		std::string sectionName;
		if (!DecodeSectionName(info, sectionName)) {
			if (!reader.Skip(static_cast<size_t>(info.dataLength))) {
				if (outError != nullptr) {
					*outError = "section_body_skip_failed";
				}
				return false;
			}
			continue;
		}

		std::vector<std::uint8_t> sectionBytes;
		if (!reader.ReadRaw(static_cast<size_t>(info.dataLength), sectionBytes)) {
			if (outError != nullptr) {
				*outError = "section_body_read_failed";
			}
			return false;
		}

		std::uint32_t sectionKey = 0;
		std::memcpy(&sectionKey, info.key, sizeof(sectionKey));
		if (sectionKey == 0x07007319u) {
			break;
		}

		NativeSectionSnapshot snapshot;
		snapshot.key = sectionKey;
		snapshot.name = std::move(sectionName);
		snapshot.flags = info.flag1;
		snapshot.data = std::move(sectionBytes);
		outSnapshots.push_back(std::move(snapshot));
	}

	return true;
}

bool IsLikelyReadableString(const std::string& text)
{
	const std::string trimmed = TrimAsciiCopy(text);
	if (trimmed.empty()) {
		return false;
	}
	for (const unsigned char ch : trimmed) {
		if (ch == '\r' || ch == '\n' || ch == '\t') {
			continue;
		}
		if (ch < 0x20 || ch == 0x7F) {
			return false;
		}
	}
	return true;
}

std::vector<std::string> ExtractReadableNullStrings(const std::vector<std::uint8_t>& bytes)
{
	std::vector<std::string> out;
	size_t i = 0;
	while (i < bytes.size()) {
		if (bytes[i] == 0) {
			++i;
			continue;
		}
		size_t j = i;
		while (j < bytes.size() && bytes[j] != 0) {
			++j;
		}
		if (j > i) {
			std::string text(reinterpret_cast<const char*>(bytes.data() + i), j - i);
			text = TrimAsciiCopy(text);
			if (IsLikelyReadableString(text)) {
				out.push_back(std::move(text));
			}
		}
		i = (j < bytes.size()) ? (j + 1) : j;
	}
	return out;
}

bool ParseEComDependencies(const std::vector<std::uint8_t>& bytes, std::vector<EComDependencyRecord>& outRecords)
{
	outRecords.clear();
	if (bytes.empty()) {
		return true;
	}

	ByteReader reader(bytes);
	const auto readInt32Array = [](ByteReader& input, std::vector<std::int32_t>& outValues) -> bool {
		outValues.clear();
		std::int32_t byteSize = 0;
		if (!input.ReadI32(byteSize) || byteSize < 0 || (byteSize % 4) != 0) {
			return false;
		}
		outValues.resize(static_cast<size_t>(byteSize / 4));
		for (size_t index = 0; index < outValues.size(); ++index) {
			if (!input.ReadI32(outValues[index])) {
				return false;
			}
		}
		return true;
	};

	std::int32_t dependencyCount = 0;
	if (!reader.ReadI32(dependencyCount) || dependencyCount < 0) {
		return false;
	}

	outRecords.reserve(static_cast<size_t>(dependencyCount));
	for (std::int32_t dependencyIndex = 0; dependencyIndex < dependencyCount; ++dependencyIndex) {
		EComDependencyRecord record;
		if (!reader.ReadI32(record.infoVersion) ||
			record.infoVersion < 0 ||
			record.infoVersion > 2 ||
			!reader.ReadI32(record.fileSize) ||
			!reader.ReadI64(record.fileTime)) {
			return false;
		}

		if (record.infoVersion >= 2) {
			std::int32_t reExportValue = 0;
			if (!reader.ReadI32(reExportValue)) {
				return false;
			}
			record.reExport = reExportValue != 0;
		}

		if (!reader.ReadDynamicText(record.name) || !reader.ReadDynamicText(record.path)) {
			return false;
		}

		std::vector<std::int32_t> starts;
		std::vector<std::int32_t> counts;
		if (!readInt32Array(reader, starts) || !readInt32Array(reader, counts) || starts.size() != counts.size()) {
			return false;
		}

		record.definedIds.reserve(starts.size());
		for (size_t rangeIndex = 0; rangeIndex < starts.size(); ++rangeIndex) {
			if (counts[rangeIndex] <= 0) {
				continue;
			}
			record.definedIds.push_back(EComDependencyRecord::DefinedIdRange {
				starts[rangeIndex],
				counts[rangeIndex],
			});
		}
		outRecords.push_back(std::move(record));
	}

	return true;
}

std::string BuildArraySuffix(const std::vector<std::int32_t>& bounds)
{
	if (bounds.empty()) {
		return std::string();
	}
	if (bounds.size() == 1 && bounds[0] == 0) {
		return "\"0\"";
	}
	std::vector<std::string> parts;
	parts.reserve(bounds.size());
	for (const auto bound : bounds) {
		parts.push_back(bound == 0 ? std::string() : std::to_string(bound));
	}
	return "\"" + JoinStrings(parts, ",") + "\"";
}


namespace epl_system_id {

constexpr std::int32_t kIdNaV = 0x0500FFFE;

constexpr std::int32_t kTypeMethod = 0x04000000;
constexpr std::int32_t kTypeGlobal = 0x05000000;
constexpr std::int32_t kTypeStaticClass = 0x09000000;
constexpr std::int32_t kTypeDll = 0x0A000000;
constexpr std::int32_t kTypeClassMember = 0x15000000;
constexpr std::int32_t kTypeConstant = 0x18000000;
constexpr std::int32_t kTypeFormClass = 0x19000000;
constexpr std::int32_t kTypeLocal = 0x25000000;
constexpr std::int32_t kTypeImageResource = 0x28000000;
constexpr std::int32_t kTypeStructMember = 0x35000000;
constexpr std::int32_t kTypeSoundResource = 0x38000000;
constexpr std::int32_t kTypeStruct = 0x41000000;
constexpr std::int32_t kTypeDllParameter = 0x45000000;
constexpr std::int32_t kTypeClass = 0x49000000;
constexpr std::int32_t kTypeForm = 0x52000000;
constexpr std::int32_t kTypeFormSelf = 0x06000000;
constexpr std::int32_t kTypeFormControl = 0x16000000;
constexpr std::int32_t kTypeFormMenu = 0x26000000;

constexpr std::int32_t kMaskType = static_cast<std::int32_t>(0xFF000000u);
constexpr std::int32_t kMaskNum = 0x00FFFFFF;

inline std::int32_t GetType(std::int32_t id)
{
	return id & kMaskType;
}

inline bool IsLibDataType(std::int32_t id)
{
	return (id & kMaskType) == 0 && id != 0;
}

inline void DecomposeLibDataTypeId(std::int32_t id, std::int16_t& outLib, std::int16_t& outType)
{
	outLib = static_cast<std::int16_t>((id >> 16) - 1);
	outType = static_cast<std::int16_t>((id & 0xFFFF) - 1);
}

}  // namespace epl_system_id

struct SupportTypeSymbols {
	std::string name;
	bool isTabControl = false;
	std::vector<std::string> memberNames;
	std::vector<std::string> eventNames;
};

struct SupportLibrarySymbols {
	bool attempted = false;
	std::string fileName;
	std::string filePath;
	std::string failureReason;
	std::string failureDetail;
	std::string loadedGuid;
	std::string loadedVersion;
	std::string commandTableError;
	int declaredCommandCount = 0;
	std::vector<std::string> commandNames;
	std::vector<bool> commandMemberOnly;
	std::vector<std::string> constantNames;
	std::vector<SupportTypeSymbols> dataTypes;
};

constexpr std::array<const char*, FIXED_WIN_UNIT_PROPERTY_COUNT> kFixedWinUnitPropertyNames = {
	"左边",
	"顶边",
	"宽度",
	"高度",
	"标记",
	"可视",
	"禁止",
	"鼠标指针",
};

constexpr size_t kMaxSupportLibraryStringLength = 4096;
constexpr int kMaxSupportLibraryArrayCount = 16384;

bool IsReadablePageProtection(const DWORD protect)
{
	if ((protect & PAGE_GUARD) != 0 || (protect & PAGE_NOACCESS) != 0) {
		return false;
	}

	switch (protect & 0xFFu) {
	case PAGE_READONLY:
	case PAGE_READWRITE:
	case PAGE_WRITECOPY:
	case PAGE_EXECUTE_READ:
	case PAGE_EXECUTE_READWRITE:
	case PAGE_EXECUTE_WRITECOPY:
		return true;
	default:
		return false;
	}
}

bool IsReadableMemoryRange(const void* address, size_t size)
{
	if (address == nullptr) {
		return false;
	}
	if (size == 0) {
		return true;
	}

	const auto* current = static_cast<const std::uint8_t*>(address);
	size_t remaining = size;
	while (remaining > 0) {
		MEMORY_BASIC_INFORMATION mbi = {};
		if (VirtualQuery(current, &mbi, sizeof(mbi)) != sizeof(mbi)) {
			return false;
		}
		if (mbi.State != MEM_COMMIT || !IsReadablePageProtection(mbi.Protect)) {
			return false;
		}

		const auto regionBase = static_cast<const std::uint8_t*>(mbi.BaseAddress);
		const size_t offset = static_cast<size_t>(current - regionBase);
		if (offset >= mbi.RegionSize) {
			return false;
		}

		const size_t available = mbi.RegionSize - offset;
		if (available >= remaining) {
			return true;
		}

		current += available;
		remaining -= available;
	}

	return true;
}

size_t GetSafeCStringLength(const char* text, const size_t maxLength)
{
	if (text == nullptr) {
		return 0;
	}

#if defined(_MSC_VER)
	size_t length = 0;
	__try {
		for (; length < maxLength; ++length) {
			if (text[length] == '\0') {
				break;
			}
		}
	}
	__except (EXCEPTION_EXECUTE_HANDLER) {
		return static_cast<size_t>(-1);
	}
	return length;
#else
	size_t index = 0;
	for (; index < maxLength; ++index) {
		if (text[index] == '\0') {
			return index;
		}
	}
	return index;
#endif
}


thread_local bool g_supportLibraryStringsAreUtf8 = false;

bool IsUtf8SupportLibraryField(const char* text)
{
	const size_t length = GetSafeCStringLength(text, kMaxSupportLibraryStringLength);
	if (length == static_cast<size_t>(-1) || length == 0) return false;
	const std::string raw(text, length);
	const bool hasNonAscii = std::any_of(raw.begin(), raw.end(), [](const unsigned char value) {
		return value >= 0x80;
	});
	if (!hasNonAscii) return false;
	return MultiByteToWideChar(
		CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), static_cast<int>(raw.size()), nullptr, 0) > 0;
}

bool DetectUtf8SupportLibraryStrings(const LIB_INFO* libInfo)
{
	if (libInfo == nullptr) return false;
	unsigned int utf8FieldCount = 0;
	for (const char* field : { libInfo->m_szName, libInfo->m_szExplain, libInfo->m_szAuthor }) {
		if (IsUtf8SupportLibraryField(field)) ++utf8FieldCount;
	}
	// A legacy GBK byte sequence can occasionally pass a UTF-8 validity test.
	// Requiring agreement across independent identity fields avoids changing a
	// classic FNE's encoding because of one accidental byte sequence.
	return utf8FieldCount >= 2;
}

class SupportLibraryStringEncodingScope {
public:
	explicit SupportLibraryStringEncodingScope(const bool utf8)
		: previous_(g_supportLibraryStringsAreUtf8)
	{
		g_supportLibraryStringsAreUtf8 = utf8;
	}
	~SupportLibraryStringEncodingScope()
	{
		g_supportLibraryStringsAreUtf8 = previous_;
	}
private:
	bool previous_ = false;
};

std::string ReadSupportLibraryName(const char* text)
{
	const size_t length = GetSafeCStringLength(text, kMaxSupportLibraryStringLength);
	if (length == static_cast<size_t>(-1)) {
		return std::string();
	}
	if (text == nullptr || length == 0) {
		return std::string();
	}

	const std::string raw(text, length);
	// The FNE format has two historical string encodings. Classic Win32 FNEs
	// publish the active code page (GBK on a Chinese Windows installation),
	// while the x64 FNEs used by the independent compiler publish UTF-8. A
	// byte sequence such as GBK "小时" (D0 A1 CA B1) is also valid UTF-8, so
	// validity probing alone is not an encoding discriminator.
#if defined(_WIN64) || defined(_M_X64)
	const int wideLength = MultiByteToWideChar(
		CP_UTF8,
		MB_ERR_INVALID_CHARS,
		raw.data(),
		static_cast<int>(raw.size()),
		nullptr,
		0);
	if (wideLength <= 0) {
		return raw;
	}
	std::wstring wide(static_cast<size_t>(wideLength), L'\0');
	if (MultiByteToWideChar(
		CP_UTF8,
		MB_ERR_INVALID_CHARS,
		raw.data(),
		static_cast<int>(raw.size()),
		wide.data(),
		wideLength) <= 0) {
		return raw;
	}
	const int localLength = WideCharToMultiByte(
		CP_ACP,
		0,
		wide.data(),
		wideLength,
		nullptr,
		0,
		nullptr,
		nullptr);
	if (localLength <= 0) {
		return raw;
	}
	std::string local(static_cast<size_t>(localLength), '\0');
	if (WideCharToMultiByte(
		CP_ACP,
		0,
		wide.data(),
		wideLength,
		local.data(),
		localLength,
		nullptr,
		nullptr) <= 0) {
		return raw;
	}
	return local;
#else
	if (g_supportLibraryStringsAreUtf8) {
		const int wideLength = MultiByteToWideChar(
			CP_UTF8,
			MB_ERR_INVALID_CHARS,
			raw.data(),
			static_cast<int>(raw.size()),
			nullptr,
			0);
		if (wideLength > 0) {
			std::wstring wide(static_cast<size_t>(wideLength), L'\0');
			if (MultiByteToWideChar(
				CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), static_cast<int>(raw.size()),
				wide.data(), wideLength) > 0) {
				const int localLength = WideCharToMultiByte(
					CP_ACP, 0, wide.data(), wideLength, nullptr, 0, nullptr, nullptr);
				if (localLength > 0) {
					std::string local(static_cast<size_t>(localLength), '\0');
					if (WideCharToMultiByte(
						CP_ACP, 0, wide.data(), wideLength, local.data(), localLength, nullptr, nullptr) > 0) {
						return local;
					}
				}
			}
		}
	}
	return raw;
#endif
}

std::vector<std::string> BuildSupportTypeMemberNames(const LIB_DATA_TYPE_INFO& dataType)
{
	std::vector<std::string> memberNames;
	const bool isWinUnit =
		(dataType.m_dwState & LDT_WIN_UNIT) != 0 &&
		(dataType.m_dwState & LDT_ENUM) == 0;
	if (support_library_runtime::UsesPropertyTable(dataType)) {
		if (dataType.m_nPropertyCount > 0 &&
			dataType.m_nPropertyCount <= kMaxSupportLibraryArrayCount &&
			dataType.m_pPropertyBegin != nullptr &&
			IsReadableMemoryRange(
				dataType.m_pPropertyBegin,
				sizeof(UNIT_PROPERTY) * static_cast<size_t>(dataType.m_nPropertyCount))) {
			memberNames.reserve(static_cast<size_t>(dataType.m_nPropertyCount));
			for (int propertyIndex = 0; propertyIndex < dataType.m_nPropertyCount; ++propertyIndex) {
				memberNames.emplace_back(ReadSupportLibraryName(dataType.m_pPropertyBegin[propertyIndex].m_szName));
			}
			return memberNames;
		}

		if (!isWinUnit) {
			return memberNames;
		}
		memberNames.reserve(kFixedWinUnitPropertyNames.size());
		for (const char* name : kFixedWinUnitPropertyNames) {
			memberNames.emplace_back(name == nullptr ? "" : name);
		}
		return memberNames;
	}

	if (dataType.m_nElementCount > 0 &&
		dataType.m_nElementCount <= kMaxSupportLibraryArrayCount &&
		dataType.m_pElementBegin != nullptr &&
		IsReadableMemoryRange(
			dataType.m_pElementBegin,
			sizeof(LIB_DATA_TYPE_ELEMENT) * static_cast<size_t>(dataType.m_nElementCount))) {
		memberNames.reserve(static_cast<size_t>(dataType.m_nElementCount));
		for (int memberIndex = 0; memberIndex < dataType.m_nElementCount; ++memberIndex) {
			memberNames.emplace_back(ReadSupportLibraryName(dataType.m_pElementBegin[memberIndex].m_szName));
		}
	}
	return memberNames;
}

std::vector<std::string> BuildSupportTypeEventNames(const LIB_DATA_TYPE_INFO& dataType)
{
	std::vector<std::string> eventNames;
	if (dataType.m_nEventCount <= 0 ||
		dataType.m_nEventCount > kMaxSupportLibraryArrayCount ||
		dataType.m_pEventBegin == nullptr ||
		!IsReadableMemoryRange(dataType.m_pEventBegin, sizeof(EVENT_INFO))) {
		return eventNames;
	}

	// EVENT_INFO2 keeps EVENT_INFO as a prefix, but old FNEs still publish
	// an EVENT_INFO array.  The two layouts have different strides, so using
	// EVENT_INFO2[] for every library shifts all events after the first one.
	const auto* first = reinterpret_cast<const EVENT_INFO*>(dataType.m_pEventBegin);
	const bool version2 = (first->m_dwState & EV_IS_VER2) != 0;
	const size_t stride = version2 ? sizeof(EVENT_INFO2) : sizeof(EVENT_INFO);
	if (!IsReadableMemoryRange(
			dataType.m_pEventBegin,
			stride * static_cast<size_t>(dataType.m_nEventCount))) {
		return eventNames;
	}

	eventNames.reserve(static_cast<size_t>(dataType.m_nEventCount));
	for (int eventIndex = 0; eventIndex < dataType.m_nEventCount; ++eventIndex) {
		const auto* address = reinterpret_cast<const std::uint8_t*>(dataType.m_pEventBegin) +
			stride * static_cast<size_t>(eventIndex);
		const char* name = version2
			? reinterpret_cast<const EVENT_INFO2*>(address)->m_szName
			: reinterpret_cast<const EVENT_INFO*>(address)->m_szName;
		eventNames.emplace_back(ReadSupportLibraryName(name));
	}
	return eventNames;
}

std::vector<std::filesystem::path> BuildSupportLibraryCandidatePaths(
    const std::string& sourcePath,
    const std::string& libraryFileName,
    const std::vector<std::filesystem::path>* configuredDirectories,
    const bool restrictToConfiguredDirectories)
{
    return e_language_environment::BuildSupportLibraryCandidates(
        Utf8PathToPath(sourcePath), std::filesystem::path(libraryFileName),
        configuredDirectories == nullptr ? std::vector<std::filesystem::path>{} : *configuredDirectories,
        restrictToConfiguredDirectories);
}

bool IsCoreSupportLibraryFileName(const std::string& fileName)
{
	std::filesystem::path path(fileName);
	std::string normalized = TrimAsciiCopy(path.filename().string());
	if (normalized.empty()) {
		normalized = TrimAsciiCopy(fileName);
	}
	std::transform(
		normalized.begin(),
		normalized.end(),
		normalized.begin(),
		[](const unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
	if (normalized == "krnln" || normalized == "krnln.fne") {
		return true;
	}
	const std::filesystem::path normalizedPath(normalized);
	return normalizedPath.stem().string() == "krnln";
}

enum class CoreSupportLibraryIssue {
	NotFound,
	LoadFailed,
	SymbolReadFailed,
};

std::string BuildCoreSupportLibraryWarning(
	const CoreSupportLibraryIssue issue,
	const std::string& fileName,
	const std::string& candidatePath,
	const DWORD errorCode)
{
	const std::string displayName = fileName.empty() ? "krnln.fne" : fileName;
	std::ostringstream stream;
	switch (issue) {
	case CoreSupportLibraryIssue::NotFound:
		stream << Utf8Literal(u8"未找到核心支持库 ") << displayName
			<< Utf8Literal(u8"。它是所有易语言源码都必须引用的核心支持库。当前仍会继续处理，但支持库命令名可能退化为 _Lib0CmdXXX，AI 解读和部分回包场景会受影响。")
			<< Utf8Literal(u8"请检查易语言安装目录及其上级 lib，或注册表 E.Document\\Shell\\Open\\Command。");
		break;
	case CoreSupportLibraryIssue::LoadFailed:
		stream << Utf8Literal(u8"已找到核心支持库 ") << displayName;
		if (!candidatePath.empty()) {
			stream << Utf8Literal(u8"（") << candidatePath << Utf8Literal(u8"）");
		}
		stream << Utf8Literal(u8"，但加载失败");
		if (errorCode != ERROR_SUCCESS) {
			stream << Utf8Literal(u8"，Win32 错误=") << errorCode;
		}
		stream << Utf8Literal(u8"。");
		if (errorCode == ERROR_BAD_EXE_FORMAT) {
			stream << Utf8Literal(u8"这通常表示当前 e-packager 与支持库位数不匹配，例如 x64 的 e-packager 尝试加载 x86 的 krnln.fne。");
		}
		else {
			stream << Utf8Literal(u8"这通常表示文件损坏、依赖缺失，或当前进程无法直接加载该支持库。");
		}
		stream << Utf8Literal(u8"当前仍会继续处理，但支持库命令名可能退化为 _Lib0CmdXXX。");
		break;
	case CoreSupportLibraryIssue::SymbolReadFailed:
		stream << Utf8Literal(u8"已加载核心支持库 ") << displayName;
		if (!candidatePath.empty()) {
			stream << Utf8Literal(u8"（") << candidatePath << Utf8Literal(u8"）");
		}
		stream << Utf8Literal(u8"，但无法读取 GetLibInfo 导出的命令/类型符号。当前仍会继续处理，但支持库命令名可能退化为 _Lib0CmdXXX。");
		break;
	}
	return stream.str();
}

class SymbolResolver {
public:
	SymbolResolver(
		const ProgramSection& program,
		const ResourceSection& resources,
		const std::string& sourcePath,
		const std::vector<RemovedDefinedItemInfo>* removedDefinedItems = nullptr,
		const std::vector<std::filesystem::path>* supportLibrarySearchDirectories = nullptr,
		const bool restrictSupportLibrarySearch = false)
		: m_program(program)
		, m_resources(resources)
		, m_sourcePath(sourcePath)
		, m_sourceFileKind(DetectSourceFileKindFromPath(sourcePath))
		, m_removedDefinedItems(removedDefinedItems)
		, m_supportLibrarySearchDirectories(supportLibrarySearchDirectories)
		, m_restrictSupportLibrarySearch(restrictSupportLibrarySearch)
	{
		m_functionById.reserve(program.functions.size());
		for (const auto& function : program.functions) m_functionById.emplace(function.header.dwId, &function);
		BuildClassTypePageMap();
		BuildUserNameCache();
		BuildReferenceIndexes();
		for (const auto& type : program.dataTypes)
			for (const auto& member : type.members) {
				m_declaredMembers[type.header.dwId].insert(member.marker);
				m_variableTypes[member.marker] = member.dataType;
			}
		for (const auto& page : program.codePages)
			for (const auto& member : page.pageVars) {
				m_declaredMembers[page.header.dwId].insert(member.marker);
				m_variableTypes[member.marker] = member.dataType;
			}
		for (const auto& function : program.functions) {
			m_variableTypes[function.header.dwId] = function.returnType;
			for (const auto& variable : function.params) m_variableTypes[variable.marker] = variable.dataType;
			for (const auto& variable : function.locals) m_variableTypes[variable.marker] = variable.dataType;
		}
		for (const auto& variable : program.globals) m_variableTypes[variable.marker] = variable.dataType;
	}

	std::vector<const FunctionInfo*> CollectPageFunctions(const CodePageInfo& page) const
	{
		std::vector<const FunctionInfo*> functions;
		functions.reserve(page.functionIds.size());
		for (const auto id : page.functionIds)
			if (const auto found = m_functionById.find(id); found != m_functionById.end()) functions.push_back(found->second);
		return functions;
	}

	std::string ResolveType(std::int32_t typeValue)
	{
		if (const auto found = m_resolvedTypeNames.find(typeValue); found != m_resolvedTypeNames.end()) return found->second;
		auto name = ResolveTypeUncached(typeValue);
		m_resolvedTypeNames.emplace(typeValue, name);
		return name;
	}

	std::string ResolveUserName(std::int32_t id) const
	{
		if (const auto it = m_userNameCache.find(id); it != m_userNameCache.end()) {
			return it->second;
		}

		if (m_ideDisplay) return {};
		if (const auto found = m_unresolvedNames.find(id); found != m_unresolvedNames.end()) return found->second;
		auto name = MakeUnresolvedName(id);
		// 占位别名不能与真实声明同名；身份来自缺失 ID，而不是名称形状。
		while (std::any_of(m_userNameCache.begin(), m_userNameCache.end(),
			[&](const auto& item) { return item.second == name; })) name += "_";
		m_unresolvedNames.emplace(id, name);
		return name;
	}

	std::string ResolveDeclarationName(const std::string& rawName, const std::string& comment, std::int32_t id) const
	{
		auto name = TrimAsciiCopy(rawName);
		if (name.empty()) name = ParseDebugSymbolName(comment);
		return name.empty() ? ResolveUserName(id) : name;
	}

	void SetIdeDisplay(bool enabled) { m_ideDisplay = enabled; m_resolvedTypeNames.clear(); }
	bool IsIdeDisplay() const { return m_ideDisplay; }

	std::string MakeUnresolvedName(std::int32_t id) const
	{
		switch (epl_system_id::GetType(id)) {
		case epl_system_id::kTypeMethod: return "_Sub_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeGlobal: return "_Global_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeStaticClass: return "_Mod_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeDll: return "_Dll_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeClassMember: return "_Mem_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeFormControl: return "_Control_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeFormMenu: return "_Menu_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeConstant: return "_Const_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeFormClass: return "_FormCls_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeLocal: return "_Local_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeImageResource: return "_Img_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeSoundResource: return "_Sound_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeStructMember: return "_StructMem_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeStruct: return "_Struct_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeDllParameter: return "_DllParam_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeClass: return "_Cls_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeForm: return "_Form_0x" + ToHexSuffix(id);
		case epl_system_id::kTypeFormSelf: return std::string();
		default: break;
		}

		std::ostringstream stream;
		stream << "_User_0x" << std::hex << std::uppercase << static_cast<std::uint32_t>(id);
		return stream.str();
	}

	std::vector<BundleUnresolvedVariable> UnresolvedVariables(std::int32_t methodId) const
	{
		const auto found = m_unresolvedVariables.find(methodId);
		return found == m_unresolvedVariables.end() ? std::vector<BundleUnresolvedVariable>{} : found->second;
	}

	std::vector<BundleNativeReference> IdentityReferences(std::int32_t methodId) const
	{
		const auto it = m_identityReferences.find(methodId);
		return it == m_identityReferences.end() ? std::vector<BundleNativeReference>{} : it->second;
	}

	const auto& NativeNames() const { return m_userNameCache; }
	const auto& ControlOwners() const { return m_controlFormById; }

	void BeginBody(const std::vector<std::string>* lines) { m_renderedLines = lines; }

	auto TakeBindings(std::int32_t methodId)
	{
		auto found = m_bindings.find(methodId);
		return found == m_bindings.end() ? std::vector<BundleNativeMethodSnapshot::BoundReference>{}
			: std::move(found->second);
	}

	std::string RecordBinding(std::int32_t id, std::int16_t library,
		const std::string& name, const std::string& kind) const
	{
		if (!m_ideDisplay && m_currentFunction && m_renderedLines && !name.empty())
			m_bindings[m_currentFunction->header.dwId].push_back({id, library, name, kind, m_renderedLines->size()});
		return name;
	}

	void HintReferenceType(std::int32_t id, std::int32_t type) const
	{
		if (!m_ideDisplay && m_currentFunction)
			m_referenceTypes[m_currentFunction->header.dwId][id] = type;
	}

	bool HasReferenceType(std::int32_t id) const
	{
		if (m_currentFunction) {
			const auto method = m_referenceTypes.find(m_currentFunction->header.dwId);
			if (method != m_referenceTypes.end()) {
				const auto value = method->second.find(id);
				if (value != method->second.end() && value->second != 0) return true;
			}
		}
		const auto declared = m_variableTypes.find(id);
		return declared != m_variableTypes.end() && declared->second != 0;
	}

	bool NeedsNativeMethodBinding(std::int32_t id)
	{
		if (!HasReferenceType(id)) return true;
		const auto found = m_variableTypes.find(id);
		if (found == m_variableTypes.end() || !epl_system_id::IsLibDataType(found->second)) return false;
		std::int16_t library = 0, type = 0;
		epl_system_id::DecomposeLibDataTypeId(found->second, library, type);
		return !EnsureSupportLibraryCacheByLibraryId(library);
	}

	// 接收对象类型或支持库元数据缺失时，调用本身仍记录了支持库和命令 ID。
	std::string ResolveNativeLibraryReference(std::int16_t library, std::int32_t command, size_t argumentCount)
	{
		if (m_ideDisplay || !m_currentFunction) return ResolveLibCmdName(library, command, false, argumentCount);
		std::string alias = "_NativeLib" + std::to_string(library) + "Cmd" + std::to_string(command);
		while (std::any_of(m_userNameCache.begin(), m_userNameCache.end(),
			[&](const auto& entry) { return entry.second == alias; })) alias += "_";
		auto& refs = m_identityReferences[m_currentFunction->header.dwId];
		if (std::none_of(refs.begin(), refs.end(), [&](const auto& ref) { return ref.name == alias; }))
			refs.push_back({command, alias, "function", 0, 0, library});
		return alias;
	}

	bool HasChangedVariableType(std::int32_t id, std::int32_t nativeType) const
	{
		const auto it = m_variableTypes.find(id);
		return it != m_variableTypes.end() && it->second != nativeType;
	}

	std::string ResolveReferenceName(std::int32_t id, const std::string& kind,
		std::int32_t ownerType = 0, std::int16_t library = -2, bool detached = false) const
	{
		if (kind == "member") {
			const auto owner = m_declaredMembers.find(ownerType);
			detached = detached || owner == m_declaredMembers.end() || !owner->second.contains(id);
		}
		if (m_ideDisplay || !m_currentFunction || (!detached && !m_retiredIds.contains(id)))
			return RecordBinding(id, library, ResolveUserName(id), kind);
		auto& alias = m_retiredAliases[id];
		if (alias.empty()) {
			alias = MakeUnresolvedName(id);
			while (std::any_of(m_userNameCache.begin(), m_userNameCache.end(),
				[&](const auto& entry) { return entry.second == alias; })) alias += "_";
		}
		auto& references = m_identityReferences[m_currentFunction->header.dwId];
		auto it = std::find_if(references.begin(), references.end(), [&](const auto& ref) {
			return ref.id == id && ref.kind == kind && ref.ownerType == ownerType;
		});
		auto type = m_referenceTypes[m_currentFunction->header.dwId][id];
		if (type == 0)
			if (const auto known = m_variableTypes.find(id); known != m_variableTypes.end()) type = known->second;
		if (it == references.end()) references.push_back({id, alias, kind, ownerType, type, library});
		else if (type != 0) it->type = type;
		return alias;
	}

	void SetCurrentFunction(const FunctionInfo* function)
	{
		m_currentFunction = function;
		m_localNames.clear();
		if (function == nullptr) return;
		for (const auto& item : function->locals) m_localNames.insert(ResolveUserName(item.marker));
		for (const auto& item : function->params) m_localNames.insert(ResolveUserName(item.marker));
	}

	std::string ResolveVariableReferenceName(std::int32_t id) const
	{
		const auto name = ResolveReferenceName(id, "variable");
		if (!name.empty() && m_currentFunction != nullptr && !m_userNameCache.contains(id)) {
			auto& references = m_unresolvedVariables[m_currentFunction->header.dwId];
			if (std::none_of(references.begin(), references.end(), [id](const auto& item) { return item.id == id; }))
				references.push_back({ id, name });
		}
		const auto kind = epl_system_id::GetType(id);
		const bool localCollision = m_localNames.contains(name);
		if (kind == epl_system_id::kTypeClassMember) {
			if (localCollision)
				if (const auto form = m_memberFormById.find(id); form != m_memberFormById.end()) return ResolveUserName(form->second) + "." + name;
		}
		if (kind != epl_system_id::kTypeFormControl && kind != epl_system_id::kTypeFormMenu) return name;
		// 控件与变量同名时显式限定窗口，保留原生 ID 所指的对象身份。
		const bool collision = localCollision || m_globalMemberNames.contains(name);
		if (collision)
			if (const auto form = m_controlFormById.find(id); form != m_controlFormById.end()) return ResolveUserName(form->second) + "." + name;
		return name;
	}

	bool TryGetMethodOwnerName(std::int32_t methodId, std::string& outName) const
	{
		if (const auto it = m_methodOwnerNameCache.find(methodId); it != m_methodOwnerNameCache.end()) {
			outName = it->second;
			return !outName.empty();
		}
		outName.clear();
		return false;
	}

	std::string ResolveLibCmdName(std::int16_t libraryIndex, std::int32_t commandId, bool qualifyGlobal, size_t argumentCount)
	{
		const auto unresolved = [&](const char* reason) {
			const auto display = UnresolvedCommandName(libraryIndex, commandId, reason);
			return m_ideDisplay || !m_currentFunction ? display : ResolveNativeLibraryReference(libraryIndex, commandId, argumentCount);
		};
		if (!EnsureSupportLibraryCacheByLibraryId(libraryIndex)) {
			return unresolved("library_metadata_unavailable");
		}

		const auto* symbols = FindSupportLibrarySymbolsByLibraryId(libraryIndex);
		if (symbols == nullptr || commandId < 0 || static_cast<size_t>(commandId) >= symbols->commandNames.size()) {
			return unresolved("command_id_out_of_range");
		}
		const std::string& name = symbols->commandNames[static_cast<size_t>(commandId)];
		if (name.empty()) return unresolved("command_name_empty_or_unreadable");
		// 原生文件允许无接收者的成员命令；裸名称不能在全局命令表中重绑。
		// 显示仍遵从 IDE，内部视图单独记录原库/命令身份。
		if (qualifyGlobal && !m_ideDisplay && m_currentFunction &&
			static_cast<size_t>(commandId) < symbols->commandMemberOnly.size() &&
			symbols->commandMemberOnly[static_cast<size_t>(commandId)]) {
			return ResolveNativeLibraryReference(libraryIndex, commandId, argumentCount);
		}
		// 用回包器的同一绑定规则检验裸名称，避免两套作用域判定逐渐分叉。
		const auto owner = m_currentFunction ? ResolveCallableOwnerId(m_currentFunction->ownerClass) : 0;
		const auto bound = BindCallable(m_callableBindings, TrimAsciiCopy(name), owner, argumentCount,
			[&]() -> std::optional<CallableSymbol> { return CallableSymbol{ libraryIndex, commandId }; });
		if (qualifyGlobal && bound && (bound->libraryId != libraryIndex || bound->methodId != commandId))
			return symbols->fileName + "::" + name;
		return RecordBinding(commandId, libraryIndex, name, "function");
	}

	std::string ResolveLibConstantName(std::int16_t libraryIndex, std::int32_t constantId)
	{
		if (!EnsureSupportLibraryCacheByLibraryId(libraryIndex)) {
			std::ostringstream stream;
			stream << "_Lib" << libraryIndex << "Const" << constantId;
			return stream.str();
		}

		const auto* symbols = FindSupportLibrarySymbolsByLibraryId(libraryIndex);
		if (symbols == nullptr || constantId < 0 || static_cast<size_t>(constantId) >= symbols->constantNames.size()) {
			std::ostringstream stream;
			stream << "_Lib" << libraryIndex << "Const" << constantId;
			return stream.str();
		}
		const std::string& name = symbols->constantNames[static_cast<size_t>(constantId)];
		return name.empty() ? std::string("_Lib") + std::to_string(libraryIndex) + "Const" + std::to_string(constantId) : RecordBinding(constantId, libraryIndex, name, "constant");
	}

	std::string ResolveLibTypeName(std::int16_t libraryIndex, std::int32_t typeId)
	{
		if (!EnsureSupportLibraryCacheByLibraryId(libraryIndex)) {
			std::ostringstream stream;
			stream << "_Lib" << libraryIndex << "Type" << typeId;
			return stream.str();
		}

		const auto* symbols = FindSupportLibrarySymbolsByLibraryId(libraryIndex);
		if (symbols == nullptr || typeId < 0 || static_cast<size_t>(typeId) >= symbols->dataTypes.size()) {
			std::ostringstream stream;
			stream << "_Lib" << libraryIndex << "Type" << typeId;
			return stream.str();
		}

		const std::string& name = symbols->dataTypes[static_cast<size_t>(typeId)].name;
		return name.empty() ? std::string("_Lib") + std::to_string(libraryIndex) + "Type" + std::to_string(typeId) : name;
	}

	std::string ResolveLibTypeMemberName(std::int16_t libraryIndex, std::int32_t typeId, std::int32_t memberId,
		bool preserveReference = false)
	{
		if (EnsureSupportLibraryCacheByLibraryId(libraryIndex)) {
			const auto* symbols = FindSupportLibrarySymbolsByLibraryId(libraryIndex);
			if (symbols && typeId >= 0 && static_cast<size_t>(typeId) < symbols->dataTypes.size()) {
				const auto& members = symbols->dataTypes[static_cast<size_t>(typeId)].memberNames;
				if (memberId >= 0 && static_cast<size_t>(memberId) < members.size() && !members[memberId].empty())
					return RecordBinding(memberId + 1, libraryIndex, members[memberId], "member");
			}
		}
		std::string name = "_Lib" + std::to_string(libraryIndex) + "Type" + std::to_string(typeId) + "Mem" + std::to_string(memberId);
		if (!preserveReference || m_ideDisplay || !m_currentFunction) return name;
		// 外部类型成员的原生编号和所属类型由表达式给出，不依赖名称或本机支持库版本。
		name = "_Native" + name.substr(1);
		while (std::any_of(m_userNameCache.begin(), m_userNameCache.end(),
			[&](const auto& entry) { return entry.second == name; })) name += "_";
		auto& refs = m_identityReferences[m_currentFunction->header.dwId];
		const auto owner = ((static_cast<std::int32_t>(libraryIndex) + 1) << 16) | (typeId + 1);
		if (std::none_of(refs.begin(), refs.end(), [&](const auto& ref) { return ref.name == name; }))
			refs.push_back({memberId + 1, name, "member", owner, 0, libraryIndex});
		return name;
	}

	std::string ResolveLibTypeEventName(std::int32_t typeValue, std::int32_t eventId)
	{
		if (eventId < 0 && eventId >= -static_cast<std::int32_t>(kCommonWindowEvents.size()))
			return std::string(kCommonWindowEvents[static_cast<size_t>(-eventId - 1)]);
		if (!epl_system_id::IsLibDataType(typeValue)) {
			return std::string("事件") + std::to_string(eventId);
		}

		std::int16_t libraryIndex = 0;
		std::int16_t typeId = 0;
		epl_system_id::DecomposeLibDataTypeId(typeValue, libraryIndex, typeId);
		if (!EnsureSupportLibraryCacheByLibraryId(libraryIndex)) {
			return std::string("_Lib") + std::to_string(libraryIndex) + "Type" + std::to_string(typeId) + "Event" + std::to_string(eventId);
		}

		const auto* symbols = FindSupportLibrarySymbolsByLibraryId(libraryIndex);
		if (symbols == nullptr || typeId < 0 || static_cast<size_t>(typeId) >= symbols->dataTypes.size()) {
			return std::string("_Lib") + std::to_string(libraryIndex) + "Type" + std::to_string(typeId) + "Event" + std::to_string(eventId);
		}

		const auto& eventNames = symbols->dataTypes[static_cast<size_t>(typeId)].eventNames;
		if (eventId < 0 || static_cast<size_t>(eventId) >= eventNames.size()) {
			return std::string("_Lib") + std::to_string(libraryIndex) + "Type" + std::to_string(typeId) + "Event" + std::to_string(eventId);
		}

		const std::string& name = eventNames[static_cast<size_t>(eventId)];
		return name.empty()
			? std::string("_Lib") + std::to_string(libraryIndex) + "Type" + std::to_string(typeId) + "Event" + std::to_string(eventId)
			: name;
	}

	bool IsTabControlDataType(std::int32_t typeValue)
	{
		const auto rawValue = static_cast<std::uint32_t>(typeValue);
		if ((rawValue & 0x80000000u) != 0) {
			return false;
		}

		const std::uint16_t supportIndex = static_cast<std::uint16_t>(rawValue >> 16);
		const std::uint16_t typeIndex = static_cast<std::uint16_t>(rawValue & 0xFFFFu);
		if (supportIndex == 0 || typeIndex == 0) {
			return false;
		}
		if (!EnsureSupportLibraryCacheByTypeIndex(supportIndex)) {
			return false;
		}

		const auto* symbols = FindSupportLibrarySymbolsByTypeIndex(supportIndex);
		if (symbols == nullptr || typeIndex > symbols->dataTypes.size()) {
			return false;
		}
		return symbols->dataTypes[static_cast<size_t>(typeIndex - 1)].isTabControl;
	}

private:
	// 模块内联可能保留上游类型 ID；名称作用域统一使用实际承载方法的代码页 ID。
	std::int32_t ResolveCallableOwnerId(std::int32_t owner) const
	{
		// 0/-1 表示无基类/根对象，不能把空内存地址索引当成实际类作用域。
		if (owner <= 0) return owner;
		if (const auto page = m_classTypePageById.find(owner); page != m_classTypePageById.end())
			return page->second;
		if (const auto type = m_typeNameId.find(owner); type != m_typeNameId.end())
			return type->second;
		return owner;
	}

	std::string ResolveTypeUncached(std::int32_t typeValue)
	{
		if (typeValue == 0) {
			return std::string();
		}
		// 易模块内联后，函数的 ownerClass 可能仍保留上游模块的
		// 类型 ID，而实际实现页使用本模块分配的代码页 ID。优先
		// 将该类型 ID 映射回承载实现的代码页，保证声明和引用一致。
		if (const auto mappedPage = m_classTypePageById.find(typeValue);
			mappedPage != m_classTypePageById.end()) {
			return ResolveUserName(mappedPage->second);
		}
		if (const auto found = m_typeNameId.find(typeValue); found != m_typeNameId.end()) return ResolveUserName(found->second);

		const std::string builtin = GetBuiltinTypeName(typeValue);
		if (!builtin.empty()) {
			if (epl_system_id::IsLibDataType(typeValue)) {
				if (m_userTypeNames.contains(builtin)) return ResolveSupportLibraryType(typeValue);
			}
			return builtin;
		}
		if (epl_system_id::IsLibDataType(typeValue)) {
			return ResolveSupportLibraryType(typeValue);
		}
		if (typeValue != 0 && epl_system_id::GetType(typeValue) != 0) {
			return ResolveUserName(typeValue);
		}
		return std::string();
	}

	std::string UnresolvedCommandName(const std::int16_t libraryIndex, const std::int32_t commandId,
		std::string reason)
	{
		const std::string placeholder = "_Lib" + std::to_string(libraryIndex) + "Cmd" + std::to_string(commandId);
		const auto* symbols = FindSupportLibrarySymbolsByLibraryId(libraryIndex);
		if (libraryIndex < 0 || static_cast<size_t>(libraryIndex) >= m_program.header.supportLibraryInfo.size()) {
			reason = "library_index_out_of_range";
		} else if (symbols != nullptr) {
			if (!symbols->commandTableError.empty()) reason = symbols->commandTableError;
			else if (!symbols->failureReason.empty()) reason = symbols->failureReason;
			else if (symbols->commandNames.empty()) reason = "command_table_empty";
		}
		std::ostringstream message;
		message << "support_command_unresolved: source=" << m_sourcePath << ", placeholder=" << placeholder
			<< ", library_index=" << libraryIndex << ", command_id=" << commandId
			<< ", reason=" << reason;
		if (m_currentFunction != nullptr) {
			message << ", function_id=" << m_currentFunction->header.dwId
				<< ", function=" << PathToUtf8(std::filesystem::path(m_currentFunction->name));
		}
		if (libraryIndex >= 0 && static_cast<size_t>(libraryIndex) < m_program.header.supportLibraryInfo.size()) {
			const auto tokens = SplitSupportLibraryTokens(m_program.header.supportLibraryInfo[libraryIndex]);
			if (tokens.size() > 1) message << ", expected_guid=" << tokens[1];
			if (tokens.size() > 2) message << ", expected_version=" << tokens[2] << (tokens.size() > 3 ? "." + tokens[3] : "");
		}
		if (symbols != nullptr) {
			message << ", library=" << PathToUtf8(std::filesystem::path(symbols->fileName))
				<< ", path=" << symbols->filePath << ", loaded_guid=" << symbols->loadedGuid
				<< ", loaded_version=" << symbols->loadedVersion
				<< ", declared_commands=" << symbols->declaredCommandCount
				<< ", decoded_commands=" << symbols->commandNames.size()
				<< ", detail=" << symbols->failureDetail;
		}
		// 同一源文件、方法和命令只报告一次，控制台与日志保留相同诊断。
		AddRuntimeWarning(message.str());
		return placeholder;
	}

	static bool IsDebugSymbolIdentifierStart(const unsigned char ch)
	{
		return ch == '_' || std::isalpha(ch) || ch >= 0x80;
	}

	static bool IsDebugSymbolIdentifierContinue(const unsigned char ch)
	{
		return ch == '_' || std::isalnum(ch) || ch >= 0x80;
	}

	static std::string ParseDebugSymbolName(const std::string& rawComment)
	{
		const std::string comment = TrimAsciiCopy(rawComment);
		if (comment.size() < 7 ||
			comment[0] != '_' ||
			comment[1] != '-' ||
			comment[2] != '@' ||
			(comment[3] != 'M' && comment[3] != 'S') ||
			comment[4] != '<' ||
			comment.back() != '>') {
			return std::string();
		}

		std::string name = comment.substr(5, comment.size() - 6);
		if (name.empty() || !IsDebugSymbolIdentifierStart(static_cast<unsigned char>(name.front()))) {
			return std::string();
		}
		for (size_t index = 1; index < name.size(); ++index) {
			if (!IsDebugSymbolIdentifierContinue(static_cast<unsigned char>(name[index]))) {
				return std::string();
			}
		}
		return name;
	}

	static std::string ToHexSuffix(std::int32_t id)
	{
		std::ostringstream stream;
		stream << std::hex << std::uppercase << static_cast<std::uint32_t>(id & epl_system_id::kMaskNum);
		return stream.str();
	}

	bool ShouldGenerateEcAnonymousNames() const
	{
		return m_sourceFileKind == SourceFileKind::EC;
	}

	static std::string BuildSequentialPlaceholderName(const std::string& prefix, int& counter)
	{
		++counter;
		return prefix + std::to_string(counter);
	}

	std::string ResolveVisibleName(
		const std::string& rawName,
		const std::string& rawComment,
		const std::string& prefix,
		int& counter) const
	{
		std::string name = TrimAsciiCopy(rawName);
		if (name.empty()) {
			name = ParseDebugSymbolName(rawComment);
		}
		if (!name.empty() || !ShouldGenerateEcAnonymousNames()) {
			return name;
		}
		return BuildSequentialPlaceholderName(prefix, counter);
	}

	void BuildClassTypePageMap()
	{
		std::unordered_set<std::int32_t> ambiguousTypeIds;
		for (const auto& page : m_program.codePages) {
			for (const std::int32_t functionId : page.functionIds) {
				const auto found = m_functionById.find(functionId);
				if (found == m_functionById.end()) continue;
				const auto* function = found->second;
				if (function->ownerClass == 0 || function->ownerClass == -1) {
					continue;
				}
				const auto [existing, inserted] = m_classTypePageById.emplace(function->ownerClass, page.header.dwId);
				if (!inserted && existing->second != page.header.dwId) {
					ambiguousTypeIds.insert(function->ownerClass);
				}
			}
		}
		for (const std::int32_t typeId : ambiguousTypeIds) {
			m_classTypePageById.erase(typeId);
		}
	}

	// 索引只在当前解析器内生效；先完成匿名名/同名类型消歧，再建立名称集合。
	// emplace 保留原遍历的首个匹配，重复 ID 和类型地址别名仍沿用原先的优先级。
	void BuildReferenceIndexes()
	{
		// 此处保留原始名称比较规则，不能与消歧后的显示名称集合合并。
		m_callableBindings.functionsByName.reserve(m_program.functions.size() + m_program.dlls.size());
		for (const auto& dll : m_program.dlls)
			m_callableBindings.functionsByName.insert_or_assign(TrimAsciiCopy(dll.name), CallableSymbol{ -3, dll.header.dwId, dll.returnType });
		for (const auto& page : m_program.codePages) m_rawTypeNames.insert(page.name);
		for (const auto& type : m_program.dataTypes) m_rawTypeNames.insert(type.name);
		for (const auto& type : m_program.dataTypes) {
			m_typeNameId.emplace(type.header.dwId, type.header.dwId);
			m_typeNameId.emplace(type.header.dwUnk, type.header.dwId);
		}
		for (const auto& page : m_program.codePages) {
			m_typeNameId.emplace(page.header.dwId, page.header.dwId);
			m_typeNameId.emplace(page.header.dwUnk, page.header.dwId);
			m_callableBindings.baseTypes.emplace(page.header.dwId, page.baseClass);
		}
		for (auto& [owner, base] : m_callableBindings.baseTypes) base = ResolveCallableOwnerId(base);
		for (const auto& function : m_program.functions) {
			const auto owner = ResolveCallableOwnerId(function.ownerClass);
			CallableSymbol symbol{ -2, function.header.dwId, function.returnType };
			symbol.maximumArguments = static_cast<std::int32_t>(function.params.size());
			for (size_t index = 0; index < function.params.size(); ++index)
				if ((function.params[index].attr & kVarAttrNullable) == 0)
					symbol.minimumArguments = static_cast<std::int32_t>(index + 1);
			const auto key = TrimAsciiCopy(function.name);
			m_callableBindings.methodsByOwnerType[owner].insert_or_assign(key, symbol);
			if (epl_system_id::GetType(owner) != epl_system_id::kTypeClass)
				m_callableBindings.functionsByName.insert_or_assign(key, symbol);
		}
		for (const auto& [id, name] : m_userNameCache) {
			const auto kind = epl_system_id::GetType(id);
			if (kind == epl_system_id::kTypeClass || kind == epl_system_id::kTypeStruct) m_userTypeNames.insert(name);
			if (kind == epl_system_id::kTypeGlobal || kind == epl_system_id::kTypeClassMember) m_globalMemberNames.insert(name);
		}
		std::unordered_set<std::int32_t> formIds;
		for (const auto& form : m_resources.forms) {
			formIds.insert(form.header.dwId);
			for (const auto& element : form.elements) {
				auto id = element.id;
				if (epl_system_id::GetType(id) == 0) id |= element.isMenu ? epl_system_id::kTypeFormMenu : epl_system_id::kTypeFormControl;
				m_controlFormById.emplace(id, form.header.dwId);
			}
		}
		for (const auto& page : m_program.codePages)
			if (formIds.contains(page.unk1))
				for (const auto& item : page.pageVars) m_memberFormById.emplace(item.marker, page.unk1);
	}

	void BuildUserNameCache()
	{
		int anonymousAssemblyCount = 0;
		int anonymousClassCount = 0;
		int anonymousMethodCount = 0;
		int anonymousGlobalCount = 0;
		int anonymousStructCount = 0;
		int anonymousDllCount = 0;
		int anonymousConstantCount = 0;
		int anonymousFormCount = 0;
		int anonymousControlCount = 0;
		int anonymousMenuCount = 0;

		for (const auto& page : m_program.codePages) {
			std::string pageName = ResolveVisibleName(
				page.name,
				page.comment,
				page.baseClass == 0 ? "匿名程序集_" : "匿名类_",
				page.baseClass == 0 ? anonymousAssemblyCount : anonymousClassCount);
			m_userNameCache[page.header.dwId] = pageName;

			int anonymousPageVarCount = 0;
			for (const auto& pageVar : page.pageVars) {
				m_userNameCache[pageVar.marker] = ResolveVisibleName(
					pageVar.name,
					pageVar.comment,
					page.baseClass == 0 ? "匿名程序集变量_" : "匿名私有成员_",
					anonymousPageVarCount);
			}
			for (const auto functionId : page.functionIds) {
				m_methodOwnerNameCache[functionId] = pageName;
			}
		}

		for (const auto& function : m_program.functions) {
			std::string functionName = ResolveVisibleName(
				function.name,
				function.comment,
				"匿名子程序_",
				anonymousMethodCount);
			// 程序头明确记录启动方法 ID；EC 的匿名显示名不能覆盖这一身份。
			if (TrimAsciiCopy(function.name).empty() && ParseDebugSymbolName(function.comment).empty() &&
				function.header.dwId == m_program.header.flag2) {
				functionName = "_启动子程序";
			}
			if (functionName.empty())
				functionName = "匿名子程序_" + std::to_string(static_cast<std::uint32_t>(function.header.dwId));
			m_userNameCache[function.header.dwId] = functionName;

			int anonymousParamCount = 0;
			for (const auto& item : function.params) {
				m_userNameCache[item.marker] = ResolveVisibleName(
					item.name,
					item.comment,
					"匿名参数_",
					anonymousParamCount);
			}

			int anonymousLocalCount = 0;
			for (const auto& item : function.locals) {
				m_userNameCache[item.marker] = ResolveVisibleName(
					item.name,
					item.comment,
					"匿名局部变量_",
					anonymousLocalCount);
				if (m_userNameCache[item.marker].empty())
					m_userNameCache[item.marker] = "匿名局部变量_" + std::to_string(static_cast<std::uint32_t>(item.marker));
			}
		}
		for (const auto& item : m_program.globals) {
			m_userNameCache[item.marker] = ResolveVisibleName(
				item.name,
				item.comment,
				"匿名全局变量_",
				anonymousGlobalCount);
		}
		for (const auto& item : m_program.dataTypes) {
			m_userNameCache[item.header.dwId] = ResolveVisibleName(
				item.name,
				item.comment,
				"匿名数据类型_",
				anonymousStructCount);

			int anonymousMemberCount = 0;
			for (const auto& member : item.members) {
				m_userNameCache[member.marker] = ResolveVisibleName(
					member.name,
					member.comment,
					"匿名成员_",
					anonymousMemberCount);
			}
		}
		for (const auto& item : m_program.dlls) {
			m_userNameCache[item.header.dwId] = ResolveVisibleName(
				item.name,
				item.comment,
				"匿名API_",
				anonymousDllCount);

			int anonymousDllParamCount = 0;
			for (const auto& param : item.params) {
				m_userNameCache[param.marker] = ResolveVisibleName(
					param.name,
					param.comment,
					"匿名参数_",
					anonymousDllParamCount);
			}
		}
		for (const auto& item : m_resources.constants) {
			std::string prefix = "匿名常量_";
			if (item.pageType == kConstPageImage) {
				prefix = "匿名图片_";
			}
			else if (item.pageType == kConstPageSound) {
				prefix = "匿名声音_";
			}
			m_userNameCache[item.marker] = ResolveVisibleName(
				item.name,
				item.comment,
				prefix,
				anonymousConstantCount);
		}
		for (const auto& item : m_resources.forms) {
			m_userNameCache[item.header.dwId] = ResolveVisibleName(
				item.name,
				item.comment,
				"匿名窗口_",
				anonymousFormCount);
			for (const auto& element : item.elements) {
				std::int32_t elementId = element.id;
				if (epl_system_id::GetType(elementId) == 0) {
					elementId |= element.isMenu ? epl_system_id::kTypeFormMenu : epl_system_id::kTypeFormControl;
				}
				m_variableTypes[elementId] = element.dataType;
				m_declaredMembers[item.header.dwId].insert(elementId);
				m_userNameCache[elementId] = ResolveVisibleName(
					element.name,
					element.comment,
					element.isMenu ? "匿名菜单_" : "匿名控件_",
					element.isMenu ? anonymousMenuCount : anonymousControlCount);
			}
		}

		if (m_removedDefinedItems != nullptr) {
			for (const auto& item : *m_removedDefinedItems) {
				const std::string name = TrimAsciiCopy(item.name);
				if (name.empty()) {
					continue;
				}

				if (const auto it = m_userNameCache.find(item.id); it != m_userNameCache.end()) {
					if (!TrimAsciiCopy(it->second).empty()) {
						continue;
					}
				}
				m_userNameCache[item.id] = name;
				m_retiredIds.insert(item.id);
			}
		}
		// 结构与类共用源码类型名空间，原生 ID 不同的同名类型必须可区分。
		std::unordered_set<std::string> typeNames;
		for (const auto& page : m_program.codePages) typeNames.insert(m_userNameCache[page.header.dwId]);
		for (const auto& type : m_program.dataTypes) {
			auto& name = m_userNameCache[type.header.dwId];
			if (name.empty()) continue;
			if (!typeNames.insert(name).second) {
				name += "__结构_" + std::to_string(static_cast<std::uint32_t>(type.header.dwId));
				while (!typeNames.insert(name).second) name += "_";
			}
		}

	}

	SupportLibrarySymbols* FindSupportLibrarySymbolsByLibraryId(std::int16_t libraryIndex)
	{
		if (libraryIndex < 0) {
			return nullptr;
		}
		return FindSupportLibrarySymbolsByTypeIndex(static_cast<std::uint16_t>(libraryIndex + 1));
	}

	SupportLibrarySymbols* FindSupportLibrarySymbolsByTypeIndex(std::uint16_t supportIndex)
	{
		if (supportIndex == 0) {
			return nullptr;
		}
		if (const auto it = m_supportCache.find(supportIndex); it != m_supportCache.end()) {
			return &it->second;
		}
		return nullptr;
	}

	bool EnsureSupportLibraryCacheByLibraryId(std::int16_t libraryIndex)
	{
		if (libraryIndex < 0) {
			return false;
		}
		return EnsureSupportLibraryCacheByTypeIndex(static_cast<std::uint16_t>(libraryIndex + 1));
	}

	bool EnsureSupportLibraryCacheByTypeIndex(std::uint16_t supportIndex)
	{
		if (supportIndex == 0) {
			return false;
		}
		if (const auto it = m_supportCache.find(supportIndex); it != m_supportCache.end()) {
			return !it->second.dataTypes.empty() || !it->second.commandNames.empty() || !it->second.constantNames.empty();
		}
		if (supportIndex > m_program.header.supportLibraryInfo.size()) {
			SupportLibrarySymbols emptySymbols;
			emptySymbols.attempted = true;
			m_supportCache.emplace(supportIndex, std::move(emptySymbols));
			return false;
		}

		SupportLibrarySymbols symbols;
		symbols.attempted = true;
		symbols.fileName = GetFirstSupportLibraryToken(m_program.header.supportLibraryInfo[static_cast<size_t>(supportIndex - 1)]);
		if (symbols.fileName.empty()) {
			symbols.failureReason = "library_name_empty";
			m_supportCache.emplace(supportIndex, std::move(symbols));
			return false;
		}

		const auto candidates = BuildSupportLibraryCandidatePaths(
			m_sourcePath,
			symbols.fileName,
			m_supportLibrarySearchDirectories,
			m_restrictSupportLibrarySearch);
		runtime_logger::LogLibrarySearch("decode", PathToUtf8(std::filesystem::path(symbols.fileName)),
			Utf8PathToPath(m_sourcePath), candidates);
		bool candidateExists = false;
		bool moduleLoaded = false;
		DWORD lastLoadError = ERROR_SUCCESS;
		std::string lastCandidatePath;
		for (const auto& path : candidates) {
			std::error_code ec;
			if (!std::filesystem::is_regular_file(path, ec)) continue;
			candidateExists = true;
			lastCandidatePath = PathToUtf8(path);
			symbols.filePath = lastCandidatePath;
			support_library_public_info::LibraryMetadata metadata;
			std::string error;
			if (!support_library_public_info::LoadSupportLibraryMetadata(path, metadata, error)) {
				lastLoadError = GetLastError();
				symbols.failureReason = "metadata_load_failed";
				symbols.failureDetail = error;
				continue;
			}
			moduleLoaded = true;
			symbols.failureReason.clear();
			symbols.failureDetail.clear();
			symbols.loadedGuid = metadata.guid;
			symbols.loadedVersion = std::to_string(metadata.majorVersion) + "." + std::to_string(metadata.minorVersion) +
				"." + std::to_string(metadata.buildNumber);
			symbols.declaredCommandCount = metadata.declaredCommandCount;
			symbols.commandTableError = metadata.commandTableError;
			symbols.filePath = lastCandidatePath;
			for (const auto& command : metadata.commands) {
				symbols.commandNames.push_back(command.name);
				symbols.commandMemberOnly.push_back(command.category == -1);
			}
			for (const auto& constant : metadata.constants) symbols.constantNames.push_back(constant.name);
			for (const auto& type : metadata.dataTypes) {
				SupportTypeSymbols info;
				info.name = type.name;
				info.isTabControl = (type.state & LDT_IS_TAB_UNIT) != 0;
				info.memberNames = type.propertyNames;
				if (info.memberNames.empty())
					for (const auto& member : type.elements) info.memberNames.push_back(member.name);
				info.eventNames = type.eventNames;
				symbols.dataTypes.push_back(std::move(info));
			}
			break;
		}

		const bool loaded = !symbols.dataTypes.empty() || !symbols.commandNames.empty() || !symbols.constantNames.empty();
		if (!candidateExists) {
			symbols.failureReason = "library_not_found";
			symbols.failureDetail = "no existing candidate; see support_library_search and e_language_directory diagnostics";
			runtime_logger::Write(runtime_logger::Level::Warning,
				"support_library_not_found: context=decode, name=" + PathToUtf8(std::filesystem::path(symbols.fileName)));
		}
		if (!loaded && IsCoreSupportLibraryFileName(symbols.fileName)) {
			if (!candidateExists) {
				AddRuntimeWarning(BuildCoreSupportLibraryWarning(
					CoreSupportLibraryIssue::NotFound,
					symbols.fileName,
					std::string(),
					ERROR_SUCCESS));
			}
			else if (!moduleLoaded) {
				AddRuntimeWarning(BuildCoreSupportLibraryWarning(
					CoreSupportLibraryIssue::LoadFailed,
					symbols.fileName,
					lastCandidatePath,
					lastLoadError));
			}
			else {
				AddRuntimeWarning(BuildCoreSupportLibraryWarning(
					CoreSupportLibraryIssue::SymbolReadFailed,
					symbols.fileName,
					symbols.filePath.empty() ? lastCandidatePath : symbols.filePath,
					ERROR_SUCCESS));
			}
		}
		m_supportCache.emplace(supportIndex, std::move(symbols));
		return loaded;
	}

	std::string ResolveSupportLibraryType(std::int32_t typeValue)
	{
		const auto rawValue = static_cast<std::uint32_t>(typeValue);
		if ((rawValue & 0x80000000u) != 0) {
			return std::string();
		}

		const std::uint16_t supportIndex = static_cast<std::uint16_t>(rawValue >> 16);
		const std::uint16_t typeIndex = static_cast<std::uint16_t>(rawValue & 0xFFFFu);
		if (supportIndex == 0 || typeIndex == 0) {
			return std::string();
		}
		if (!EnsureSupportLibraryCacheByTypeIndex(supportIndex)) {
			std::ostringstream stream;
			stream << "0x" << std::hex << std::uppercase << rawValue;
			return stream.str();
		}

		const auto* symbols = FindSupportLibrarySymbolsByTypeIndex(supportIndex);
		if (symbols == nullptr || typeIndex > symbols->dataTypes.size()) {
			std::ostringstream stream;
			stream << "0x" << std::hex << std::uppercase << rawValue;
			return stream.str();
		}
		const std::string& name = symbols->dataTypes[static_cast<size_t>(typeIndex - 1)].name;
		// 同名用户类与支持库类型必须在可编辑源码中消歧，防止回包变成自引用。
		const bool collision = m_rawTypeNames.contains(name);
		if (collision && !name.empty()) return symbols->fileName + "::" + name;
		return name.empty() ? std::string() : name;
	}

	const ProgramSection& m_program;
	const ResourceSection& m_resources;
	std::string m_sourcePath;
	SourceFileKind m_sourceFileKind = SourceFileKind::E;
	const std::vector<RemovedDefinedItemInfo>* m_removedDefinedItems = nullptr;
	const std::vector<std::filesystem::path>* m_supportLibrarySearchDirectories = nullptr;
	bool m_restrictSupportLibrarySearch = false;
	bool m_ideDisplay = false;
	std::unordered_map<std::int32_t, std::unordered_set<std::int32_t>> m_declaredMembers;
	std::unordered_map<std::int32_t, std::int32_t> m_variableTypes;
	std::unordered_set<std::int32_t> m_retiredIds;
	mutable std::unordered_map<std::int32_t, std::string> m_retiredAliases;
	const std::vector<std::string>* m_renderedLines = nullptr;
	mutable std::unordered_map<std::int32_t, std::vector<BundleNativeMethodSnapshot::BoundReference>> m_bindings;
	mutable std::unordered_map<std::int32_t, std::vector<BundleNativeReference>> m_identityReferences;
	mutable std::unordered_map<std::int32_t, std::unordered_map<std::int32_t, std::int32_t>> m_referenceTypes;
	const FunctionInfo* m_currentFunction = nullptr;
	mutable std::unordered_map<std::int32_t, std::vector<BundleUnresolvedVariable>> m_unresolvedVariables;
	mutable std::unordered_map<std::int32_t, std::string> m_unresolvedNames;
	std::unordered_map<std::int32_t, std::string> m_userNameCache;
	std::unordered_map<std::int32_t, std::string> m_resolvedTypeNames;
	std::unordered_set<std::string> m_rawTypeNames;
	CallableBindingTables m_callableBindings;
	std::unordered_map<std::int32_t, const FunctionInfo*> m_functionById;
	std::unordered_map<std::int32_t, std::int32_t> m_typeNameId, m_memberFormById, m_controlFormById;
	std::unordered_set<std::string> m_userTypeNames, m_globalMemberNames, m_localNames;
	std::unordered_map<std::int32_t, std::int32_t> m_classTypePageById;
	std::unordered_map<std::int32_t, std::string> m_methodOwnerNameCache;
	std::unordered_map<std::uint16_t, SupportLibrarySymbols> m_supportCache;
};

struct AnonymousTypeHints {
	std::unordered_map<std::int32_t, std::string> localTypeAliases;
	std::unordered_map<std::string, std::string> importedMemberAliases;
	std::unordered_map<std::string, std::string> importedDllParamAliases;
};

std::string BuildHintKey(const std::string& left, const std::string& right)
{
	return TrimAsciiCopy(left) + "\n" + TrimAsciiCopy(right);
}

bool IsAnonymousPlaceholderTypeName(const std::string& typeName)
{
	return
		typeName.empty() ||
		typeName.rfind("_Struct_0x", 0) == 0 ||
		typeName.rfind("匿名数据类型_", 0) == 0;
}

void SetAnonymousTypeAlias(
	std::unordered_map<std::int32_t, std::string>& aliases,
	std::int32_t typeId,
	const std::string& alias)
{
	if (typeId == 0 || alias.empty()) {
		return;
	}
	aliases.insert_or_assign(typeId, alias);
}

bool MatchAllMemberTypes(
	const std::vector<VariableInfo>& members,
	std::int32_t expectedType,
	size_t expectedCount)
{
	if (members.size() != expectedCount) {
		return false;
	}
	return std::all_of(
		members.begin(),
		members.end(),
		[expectedType](const VariableInfo& item) { return item.dataType == expectedType; });
}

bool MatchWndClassExShape(const std::vector<VariableInfo>& members)
{
	if (members.size() != 12) {
		return false;
	}
	for (size_t i = 0; i < 9; ++i) {
		if (members[i].dataType != static_cast<std::int32_t>(0x80000301u)) {
			return false;
		}
	}
	return
		members[9].dataType == static_cast<std::int32_t>(0x80000005u) &&
		members[10].dataType == static_cast<std::int32_t>(0x80000005u) &&
		members[11].dataType == static_cast<std::int32_t>(0x80000301u);
}

std::unordered_map<std::int32_t, std::string> BuildLocalAnonymousTypeAliasMap(const ModuleSections& sections)
{
	std::unordered_map<std::int32_t, std::string> aliases;
	std::unordered_set<std::string> usedAliases;
	const auto setUniqueAlias = [&](const std::int32_t typeId, const std::string& alias) {
		if (typeId == 0 || alias.empty() || aliases.contains(typeId) || usedAliases.contains(alias)) {
			return;
		}
		aliases.emplace(typeId, alias);
		usedAliases.insert(alias);
	};

	for (const auto& item : sections.program.dataTypes) {
		const std::string ownerName = TrimAsciiCopy(item.name);
		if (ownerName.empty()) {
			continue;
		}
		for (const auto& member : item.members) {
			const std::string memberName = TrimAsciiCopy(member.name);
			if (memberName.empty()) {
				continue;
			}
			if (ownerName == "WFSYSCTLBTN" && memberName == "Tips") {
				setUniqueAlias(member.dataType, "WFTIPSINFO");
			}
			else if (ownerName == "WFSHADOWINFO" && memberName == "Canvas") {
				setUniqueAlias(member.dataType, "WFCANVAS");
			}
		}
	}

	for (const auto& item : sections.program.dlls) {
		const std::string dllName = TrimAsciiCopy(item.name);
		if (dllName.empty()) {
			continue;
		}
		for (const auto& param : item.params) {
			const std::string paramName = TrimAsciiCopy(param.name);
			if (paramName.empty()) {
				continue;
			}
			if ((dllName == "GdipDrawString" || dllName == "GdipMeasureString") &&
				(paramName == "layoutRect" || paramName == "boundingBox")) {
				setUniqueAlias(param.dataType, "RectF");
			}
			else if (dllName == "RegisterClassExW" && paramName == "pcWndClassEx") {
				setUniqueAlias(param.dataType, "WNDCLASSEXW");
			}
		}
	}

	for (const auto& item : sections.program.dataTypes) {
		if (!TrimAsciiCopy(item.name).empty()) {
			continue;
		}
		if (aliases.find(item.header.dwId) != aliases.end()) {
			continue;
		}
		if (MatchAllMemberTypes(item.members, static_cast<std::int32_t>(0x80000501u), 4)) {
			setUniqueAlias(item.header.dwId, "RectF");
		}
		else if (MatchWndClassExShape(item.members)) {
			setUniqueAlias(item.header.dwId, "WNDCLASSEXW");
		}
	}

	return aliases;
}

std::vector<std::filesystem::path> BuildModuleCandidatePaths(
	const std::string& sourcePath,
	const std::string& modulePathText)
{
	return BuildModuleFileLookupCandidates(Utf8PathToPath(sourcePath), modulePathText);
}

AnonymousTypeHints BuildAnonymousTypeHints(const ModuleSections& sections, const std::string& sourcePath)
{
	AnonymousTypeHints hints;
	hints.localTypeAliases = BuildLocalAnonymousTypeAliasMap(sections);

	std::vector<EComDependencyRecord> ecomRecords;
	if (!ParseEComDependencies(sections.ecomSectionBytes, ecomRecords)) {
		return hints;
	}

	std::unordered_set<std::string> loadedPaths;
	for (const auto& record : ecomRecords) {
		const auto candidates = BuildModuleCandidatePaths(sourcePath, record.path);
		for (const auto& candidate : candidates) {
			std::error_code ec;
			if (!std::filesystem::exists(candidate, ec)) {
				continue;
			}
			const std::string normalized = candidate.lexically_normal().string();
			if (!loadedPaths.insert(normalized).second) {
				break;
			}

			ModuleSections dependencySections;
			std::string loadError;
			if (!ParseModuleSections(normalized, dependencySections, &loadError)) {
				break;
			}

			const auto dependencyAliases = BuildLocalAnonymousTypeAliasMap(dependencySections);
			for (const auto& item : dependencySections.program.dataTypes) {
				const std::string ownerName = TrimAsciiCopy(item.name);
				if (ownerName.empty()) {
					continue;
				}
				for (const auto& member : item.members) {
					const std::string memberName = TrimAsciiCopy(member.name);
					if (memberName.empty()) {
						continue;
					}
					if (const auto aliasIt = dependencyAliases.find(member.dataType); aliasIt != dependencyAliases.end()) {
						hints.importedMemberAliases[BuildHintKey(ownerName, memberName)] = aliasIt->second;
					}
				}
			}

			for (const auto& item : dependencySections.program.dlls) {
				const std::string dllName = TrimAsciiCopy(item.name);
				if (dllName.empty()) {
					continue;
				}
				for (const auto& param : item.params) {
					const std::string paramName = TrimAsciiCopy(param.name);
					if (paramName.empty()) {
						continue;
					}
					if (const auto aliasIt = dependencyAliases.find(param.dataType); aliasIt != dependencyAliases.end()) {
						hints.importedDllParamAliases[BuildHintKey(dllName, paramName)] = aliasIt->second;
					}
				}
			}
			break;
		}
	}

	return hints;
}

std::string ResolveMemberTypeWithHints(
	const VariableInfo& info,
	const std::string& ownerName,
	SymbolResolver& resolver,
	const AnonymousTypeHints& hints)
{
	std::string typeText = TrimAsciiCopy(resolver.ResolveType(info.dataType));
	if (!IsAnonymousPlaceholderTypeName(typeText)) {
		return typeText;
	}

	if (const auto it = hints.localTypeAliases.find(info.dataType); it != hints.localTypeAliases.end()) {
		return it->second;
	}
	if (const auto it = hints.importedMemberAliases.find(BuildHintKey(ownerName, info.name));
		it != hints.importedMemberAliases.end()) {
		return it->second;
	}
	return typeText;
}

std::string ResolveDllParamTypeWithHints(
	const VariableInfo& info,
	const std::string& dllName,
	SymbolResolver& resolver,
	const AnonymousTypeHints& hints)
{
	std::string typeText = TrimAsciiCopy(resolver.ResolveType(info.dataType));
	if (!IsAnonymousPlaceholderTypeName(typeText)) {
		return typeText;
	}

	if (const auto it = hints.localTypeAliases.find(info.dataType); it != hints.localTypeAliases.end()) {
		return it->second;
	}
	if (const auto it = hints.importedDllParamAliases.find(BuildHintKey(dllName, info.name));
		it != hints.importedDllParamAliases.end()) {
		return it->second;
	}
	return typeText;
}

std::string BuildVarFlags(const VariableInfo& info)
{
	std::vector<std::string> parts;
	if ((info.attr & kVarAttrByRef) != 0) {
		parts.push_back("传址");
	}
	if ((info.attr & kVarAttrNullable) != 0) {
		parts.push_back("可空");
	}
	return JoinStrings(parts, " ");
}

std::string ResolveTypeWithHints(
	const std::int32_t typeId,
	SymbolResolver& resolver,
	const AnonymousTypeHints& hints)
{
	const std::string resolved = TrimAsciiCopy(resolver.ResolveType(typeId));
	if (!IsAnonymousPlaceholderTypeName(resolved)) return resolved;
	if (const auto it = hints.localTypeAliases.find(typeId); it != hints.localTypeAliases.end()) return it->second;
	return resolved;
}

std::string BuildTypeField(const VariableInfo& info, SymbolResolver& resolver, const AnonymousTypeHints* hints = nullptr)
{
	return hints == nullptr ? TrimAsciiCopy(resolver.ResolveType(info.dataType)) : ResolveTypeWithHints(info.dataType, resolver, *hints);
}

std::string BuildMethodParameterLine(const VariableInfo& info, SymbolResolver& resolver, const AnonymousTypeHints* hints = nullptr)
{
	std::vector<std::string> flags;
	if ((info.attr & kVarAttrByRef) != 0) {
		flags.push_back("参考");
	}
	if ((info.attr & kVarAttrNullable) != 0) {
		flags.push_back("可空");
	}
	if ((info.attr & kVarAttrArray) != 0) {
		flags.push_back("数组");
	}
	return BuildDefinitionLine(
		"参数",
		{
			TrimAsciiCopy(resolver.ResolveDeclarationName(info.name, info.comment, info.marker)),
			BuildTypeField(info, resolver, hints),
			JoinStrings(flags, " "),
			info.comment,
		});
}

std::string BuildLocalVariableLine(const VariableInfo& info, SymbolResolver& resolver, const AnonymousTypeHints* hints = nullptr)
{
	return BuildDefinitionLine(
		"局部变量",
		{
			TrimAsciiCopy(resolver.ResolveDeclarationName(info.name, info.comment, info.marker)),
			BuildTypeField(info, resolver, hints),
			(info.attr & 0x0001) != 0 ? "静态" : std::string(),
			BuildArraySuffix(info.arrayBounds),
			info.comment,
		});
}

std::string BuildClassVariableLine(const VariableInfo& info, SymbolResolver& resolver, const AnonymousTypeHints* hints = nullptr)
{
	return BuildCommentedDefinitionLine(
		"程序集变量",
		{
			TrimAsciiCopy(resolver.ResolveDeclarationName(info.name, info.comment, info.marker)),
			BuildTypeField(info, resolver, hints),
			std::string(),
			BuildArraySuffix(info.arrayBounds),
			info.comment,
		});
}

std::string BuildGlobalVariableLine(const VariableInfo& info, SymbolResolver& resolver, const AnonymousTypeHints* hints = nullptr)
{
	return BuildDefinitionLine(
		"全局变量",
		{
			TrimAsciiCopy(resolver.ResolveDeclarationName(info.name, info.comment, info.marker)),
			BuildTypeField(info, resolver, hints),
			(info.attr & 0x0100) != 0 ? "公开" : std::string(),
			BuildArraySuffix(info.arrayBounds),
			info.comment,
		});
}

std::string BuildStructMemberLine(const VariableInfo& info, const std::string& resolvedType, SymbolResolver& resolver)
{
	return BuildDefinitionLine(
		"成员",
		{
			TrimAsciiCopy(resolver.ResolveDeclarationName(info.name, info.comment, info.marker)),
			resolvedType,
			(info.attr & kVarAttrByRef) != 0 ? "传址" : std::string(),
			BuildArraySuffix(info.arrayBounds),
			info.comment,
		},
		1);
}

std::string BuildDllParameterLine(const VariableInfo& info, const std::string& resolvedType, SymbolResolver& resolver)
{
	std::vector<std::string> flags;
	if ((info.attr & kVarAttrByRef) != 0) {
		flags.push_back("传址");
	}
	if ((info.attr & kVarAttrArray) != 0) {
		flags.push_back("数组");
	}
	return BuildDefinitionLine(
		"参数",
		{
			TrimAsciiCopy(resolver.ResolveDeclarationName(info.name, info.comment, info.marker)),
			resolvedType,
			JoinStrings(flags, " "),
			info.comment,
		},
		1);
}

void AppendLine(Page& page, const std::string& line)
{
	page.lines.push_back(line);
}

bool IsImportedFunction(const FunctionInfo& functionInfo)
{
	return (functionInfo.attr & 0x80) != 0;
}

std::int32_t GetUserIdNum(const std::int32_t id)
{
	return id & epl_system_id::kMaskNum;
}

bool IsDependencyDefinedId(const std::vector<EComDependencyRecord>& records, const std::int32_t id)
{
	if ((id & epl_system_id::kMaskType) == 0) {
		return false;
	}

	const std::int32_t idNum = GetUserIdNum(id);
	for (const auto& record : records) {
		for (const auto& range : record.definedIds) {
			const std::int32_t startNum = GetUserIdNum(range.start);
			if (range.count > 0 && idNum >= startNum && idNum < startNum + range.count) {
				return true;
			}
		}
	}
	return false;
}

bool IsClassHidden(const ModuleSections& sections, const std::int32_t classId)
{
	for (const auto& item : sections.classPublicities) {
		if (item.classId == classId) {
			return (item.flags & 0x2) != 0;
		}
	}
	return false;
}

bool IsStructHidden(const DataTypeInfo& item)
{
	return (item.attr & 0x2) != 0;
}

bool IsStructPublic(const DataTypeInfo& item)
{
	return (item.attr & 0x1) != 0;
}

bool IsDllHidden(const DllInfo& item)
{
	return (item.attr & 0x4) != 0;
}

bool IsGlobalHidden(const VariableInfo& item)
{
	return (item.attr & 0x0200) != 0;
}

bool IsConstantHidden(const ConstantInfo& item)
{
	return (item.attr & 0x4) != 0;
}

bool IsRootProgramPage(const CodePageInfo& page)
{
	return page.baseClass == 0;
}

bool IsAnonymousProgramPage(const CodePageInfo& page)
{
	return TrimAsciiCopy(page.name).empty();
}

bool IsAnonymousRootProgramPage(const CodePageInfo& page)
{
	return IsRootProgramPage(page) && IsAnonymousProgramPage(page);
}

std::string ResolveProgramPageLogicalName(
	const ProgramSection& program,
	const CodePageInfo& page,
	SymbolResolver& resolver)
{
	// 程序页名必须与变量/类型引用使用同一套原生符号解析规则。
	// 特别是 `.ec` 内嵌类可能没有页名，只在调试符号或可丢失段中
	// 保留导入时的类型名。
	std::string logicalName = TrimAsciiCopy(resolver.ResolveUserName(page.header.dwId));
	if (!logicalName.empty()) {
		return logicalName;
	}

	const std::string prefix = IsRootProgramPage(page) ? "匿名程序集" : "匿名类";
	size_t ordinal = 0;
	for (const auto& candidate : program.codePages) {
		if (IsRootProgramPage(candidate) != IsRootProgramPage(page) || !IsAnonymousProgramPage(candidate)) {
			continue;
		}
		++ordinal;
		if (candidate.header.dwId == page.header.dwId) {
			break;
		}
	}
	return prefix + "_" + std::to_string((std::max)(ordinal, size_t{ 1 }));
}

// 工程自己的派生类需要基类接口。仅模块内部继承不能把隐藏页变成工程源码。
bool IsRequiredBaseClass(const ModuleSections& sections,
	const std::vector<EComDependencyRecord>& dependencyRecords, std::int32_t id)
{
	return std::any_of(sections.program.codePages.begin(), sections.program.codePages.end(),
		[&](const CodePageInfo& page) {
			// 旧版写入的模块编号范围可能不完整，模块的类仍带有隐藏标记。
			return page.baseClass == id && !IsDependencyDefinedId(dependencyRecords, page.header.dwId) &&
				!IsClassHidden(sections, page.header.dwId);
		});
}

// 模块的导入函数只在独立编译、作为必要的基类接口，或目录中原本就有时导出。
bool ShouldKeepFunction(
	const ModuleSections& sections,
	const std::vector<EComDependencyRecord>& dependencyRecords,
	const CodePageInfo& page,
	const FunctionInfo& function,
	const GenerateOptions& options)
{
	return options.includeImportedFunctions || !IsImportedFunction(function) ||
		options.requiredIds.contains(function.header.dwId) ||
		IsRequiredBaseClass(sections, dependencyRecords, page.header.dwId);
}

bool ShouldKeepPage(
	const ModuleSections& sections,
	const std::vector<EComDependencyRecord>& dependencyRecords,
	const CodePageInfo& page,
	const std::vector<const FunctionInfo*>& functions,
	const GenerateOptions& options)
{
	if (page.name == "__HIDDEN_TEMP_MOD__") {
		return false;
	}
	// 易模块已经把其上游模块的实现复制进原生程序段。独立编译时
	// 必须保留这些隐藏页和导入函数，才能在不重新加载上游 .ec 的
	// 前提下重建该模块的完整实现闭包。
	if (options.includeImportedFunctions || options.requiredIds.contains(page.header.dwId) ||
		IsRequiredBaseClass(sections, dependencyRecords, page.header.dwId)) {
		return true;
	}
	if (IsClassHidden(sections, page.header.dwId) || IsDependencyDefinedId(dependencyRecords, page.header.dwId)) {
		// 隐藏导入类上的本地扩展仍是用户源码，不能连同导入实现一并过滤。
		return std::any_of(functions.begin(), functions.end(), [&](const FunctionInfo* method) {
			return method != nullptr && !IsImportedFunction(*method) &&
				!IsDependencyDefinedId(dependencyRecords, method->header.dwId);
		});
	}
	if (IsAnonymousProgramPage(page)) {
		if (!IsRootProgramPage(page)) {
			return false;
		}
		if (!page.pageVars.empty()) {
			return true;
		}
		return std::any_of(
			functions.begin(),
			functions.end(),
			[](const FunctionInfo* item) { return item != nullptr && !IsImportedFunction(*item); });
	}
	if (options.includeImportedPages) {
		return true;
	}
	if (functions.empty()) {
		return true;
	}
	return std::any_of(
		functions.begin(),
		functions.end(),
		[](const FunctionInfo* item) { return item != nullptr && !IsImportedFunction(*item); });
}

std::string BuildVersionText(const ModuleSections& sections)
{
	if (sections.hasUserInfo) {
		return std::to_string(sections.userInfo.version1) + "." + std::to_string(sections.userInfo.version2);
	}
	if (sections.hasSystemInfo) {
		return std::to_string(sections.systemInfo.compileMajor) + "." + std::to_string(sections.systemInfo.compileMinor);
	}
	return "0.0";
}

void BuildDependencies(const ModuleSections& sections, Document& outDocument)
{
	TraceLine("BuildDependencies begin");
	for (const auto& rawText : sections.program.header.supportLibraryInfo) {
		const auto tokens = SplitSupportLibraryTokens(rawText);
		if (tokens.empty()) {
			continue;
		}

		Dependency item;
		item.kind = DependencyKind::ELib;
		item.fileName = tokens.size() > 0 ? tokens[0] : std::string();
		item.guid = tokens.size() > 1 ? tokens[1] : std::string();
		item.versionText = tokens.size() > 2 ? tokens[2] : std::string();
		const std::string majorOrMinor = tokens.size() > 3 ? tokens[3] : std::string();
		item.name = tokens.size() > 4 ? tokens[4] : majorOrMinor;
		if (item.name.empty()) {
			item.name = item.fileName;
		}
		if (!majorOrMinor.empty() && !item.versionText.empty()) {
			item.versionText += "." + majorOrMinor;
		}
		outDocument.dependencies.push_back(std::move(item));
	}
	TraceLine("BuildDependencies support_lib_done count=" + std::to_string(outDocument.dependencies.size()));

	std::vector<EComDependencyRecord> ecomRecords;
	TraceLine("BuildDependencies ecom_parse_begin bytes=" + std::to_string(sections.ecomSectionBytes.size()));
	if (ParseEComDependencies(sections.ecomSectionBytes, ecomRecords)) {
		TraceLine("BuildDependencies ecom_parse_ok count=" + std::to_string(ecomRecords.size()));
		for (const auto& record : ecomRecords) {
			Dependency item;
			item.kind = DependencyKind::ECom;
			item.name = record.name;
			item.path = record.path;
			item.reExport = record.reExport;
			item.definedIds.reserve(record.definedIds.size());
			for (const auto& range : record.definedIds) {
				item.definedIds.push_back(DependencyDefinedIdRange{
					range.start,
					range.count,
				});
			}
			outDocument.dependencies.push_back(std::move(item));
		}
	}
	TraceLine("BuildDependencies end count=" + std::to_string(outDocument.dependencies.size()));
}

std::string BuildIndent(int level)
{
	return std::string(static_cast<size_t>(level > 0 ? level : 0) * 4, ' ');
}

std::string FormatNumberLiteral(double value)
{
	if (std::isfinite(value)) {
		const double rounded = std::round(value);
		if (std::fabs(value - rounded) < 1e-12 &&
			rounded >= static_cast<double>((std::numeric_limits<long long>::min)()) &&
			rounded <= static_cast<double>((std::numeric_limits<long long>::max)())) {
			return std::to_string(static_cast<long long>(rounded));
		}
	}

	std::ostringstream stream;
	stream << std::fixed << std::setprecision(15) << value;
	std::string text = stream.str();
	while (!text.empty() && text.back() == '0') {
		text.pop_back();
	}
	if (!text.empty() && text.back() == '.') {
		text.pop_back();
	}
	if (text == "-0") {
		text = "0";
	}
	return text.empty() ? "0" : text;
}

std::string FormatDateLiteral(double value)
{
	SYSTEMTIME systemTime = {};
	if (VariantTimeToSystemTime(value, &systemTime) == FALSE) {
		return "[]";
	}

	std::ostringstream stream;
	stream << "[";
	stream << std::setfill('0') << std::setw(4) << systemTime.wYear << "年";
	stream << std::setfill('0') << std::setw(2) << systemTime.wMonth << "月";
	stream << std::setfill('0') << std::setw(2) << systemTime.wDay << "日";
	if (systemTime.wHour != 0 || systemTime.wMinute != 0 || systemTime.wSecond != 0) {
		stream << std::setfill('0') << std::setw(2) << systemTime.wHour << "时";
		stream << std::setfill('0') << std::setw(2) << systemTime.wMinute << "分";
		stream << std::setfill('0') << std::setw(2) << systemTime.wSecond << "秒";
	}
	stream << "]";
	return stream.str();
}

enum class ExprKind {
	DefaultValue,
	ParamListEnd,
	ArrayLiteralEnd,
	Number,
	Bool,
	Date,
	String,
	Constant,
	EnumConstant,
	Variable,
	MethodPtr,
	ArrayLiteral,
	AccessArray,
	AccessMember,
	Call,
};

struct Expr {
	ExprKind kind = ExprKind::DefaultValue;
	double numberValue = 0.0;
	bool boolValue = false;
	std::int32_t intValue1 = 0;
	std::int32_t intValue2 = 0;
	std::int32_t intValue3 = 0;
	std::int16_t shortValue1 = 0;
	std::int16_t shortValue2 = 0;
	bool flagValue = false;
	bool unexamined = false;
	bool commentPresent = false;
	std::string text;
	std::unique_ptr<Expr> target;
	std::unique_ptr<Expr> extra;
	std::vector<std::unique_ptr<Expr>> items;
};

enum class StatementKind {
	Expression,
	Unexamined,
	IfTrue,
	IfElse,
	WhileLoop,
	DoWhileLoop,
	CounterLoop,
	ForLoop,
	SwitchBlock,
};

struct StatementBlock;

struct SwitchCase {
	std::unique_ptr<Expr> condition;
	std::string unexaminedCode;
	std::string comment;
	bool commentPresent = false;
	bool mask = false;
	std::unique_ptr<StatementBlock> block;
};

struct Statement {
	StatementKind kind = StatementKind::Expression;
	bool mask = false;
	bool maskOnEnd = false;
	bool commentPresent = false;
	bool endCommentPresent = false;
	std::string comment;
	std::string commentOnEnd;
	std::string unexaminedCode;
	std::unique_ptr<Expr> expression;
	std::unique_ptr<Expr> condition;
	std::unique_ptr<Expr> expr2;
	std::unique_ptr<Expr> expr3;
	std::unique_ptr<Expr> expr4;
	std::unique_ptr<StatementBlock> block;
	std::unique_ptr<StatementBlock> elseBlock;
	std::unique_ptr<StatementBlock> defaultBlock;
	std::vector<SwitchCase> switchCases;
};

struct StatementBlock {
	std::vector<Statement> items;
};

struct OperatorInfo {
	const char* text = "";
	int precedence = 0;
	enum class Type {
		Unary,
		Binary,
		Multi,
	} type = Type::Binary;
};

std::string RenderExpr(const Expr& expr, SymbolResolver& resolver, int expectedLowestPrecedence = (std::numeric_limits<int>::max)());
bool ParseExpression(ByteReader& reader, std::unique_ptr<Expr>& outExpr, std::string* outError, bool parseMember = true);
bool ParseStatementBlock(
	ByteReader& reader,
	std::unique_ptr<StatementBlock>& outBlock,
	std::string* outError,
	bool stopOnLoopTailCall);
void AppendStatementLines(const StatementBlock& block, SymbolResolver& resolver, int indent, std::vector<std::string>& outLines);

bool TryGetOperatorInfo(std::int32_t methodId, OperatorInfo& outInfo)
{
	switch (methodId) {
	case 15: outInfo = { "×", 2, OperatorInfo::Type::Multi }; return true;
	case 16: outInfo = { "÷", 2, OperatorInfo::Type::Multi }; return true;
	case 17: outInfo = { "\\", 3, OperatorInfo::Type::Multi }; return true;
	case 18: outInfo = { "％", 4, OperatorInfo::Type::Multi }; return true;
	case 19: outInfo = { "＋", 5, OperatorInfo::Type::Multi }; return true;
	case 20: outInfo = { "－", 5, OperatorInfo::Type::Multi }; return true;
	case 21: outInfo = { "－", 1, OperatorInfo::Type::Unary }; return true;
	case 38: outInfo = { "＝", 6, OperatorInfo::Type::Binary }; return true;
	case 39: outInfo = { "≠", 6, OperatorInfo::Type::Binary }; return true;
	case 40: outInfo = { "＜", 6, OperatorInfo::Type::Binary }; return true;
	case 41: outInfo = { "＞", 6, OperatorInfo::Type::Binary }; return true;
	case 42: outInfo = { "≤", 6, OperatorInfo::Type::Binary }; return true;
	case 43: outInfo = { "≥", 6, OperatorInfo::Type::Binary }; return true;
	case 44: outInfo = { "?=", 6, OperatorInfo::Type::Binary }; return true;
	case 45: outInfo = { "且", 7, OperatorInfo::Type::Multi }; return true;
	case 46: outInfo = { "或", 8, OperatorInfo::Type::Multi }; return true;
	case 52: outInfo = { "＝", 9, OperatorInfo::Type::Binary }; return true;
	default: return false;
	}
}

std::string RenderExprList(const std::vector<std::unique_ptr<Expr>>& items, SymbolResolver& resolver)
{
	std::string out;
	for (size_t i = 0; i < items.size(); ++i) {
		if (i > 0) {
			out += ", ";
		}
		out += items[i] == nullptr ? std::string() : RenderExpr(*items[i], resolver);
	}
	return out;
}

std::string RenderExpr(const Expr& expr, SymbolResolver& resolver, int expectedLowestPrecedence)
{
	switch (expr.kind) {
	case ExprKind::DefaultValue:
	case ExprKind::ParamListEnd:
	case ExprKind::ArrayLiteralEnd:
		return std::string();
	case ExprKind::Number:
		return FormatNumberLiteral(expr.numberValue);
	case ExprKind::Bool:
		return expr.boolValue ? "真" : "假";
	case ExprKind::Date:
		return FormatDateLiteral(expr.numberValue);
	case ExprKind::String:
		return BuildDumpTextLiteral(expr.text, false);
	case ExprKind::Constant:
		return expr.shortValue1 == -2
			? "#" + resolver.ResolveReferenceName(expr.intValue1, "constant")
			: "#" + resolver.ResolveLibConstantName(expr.shortValue1, expr.intValue1);
	case ExprKind::EnumConstant:
		return "#" + resolver.ResolveLibTypeName(expr.shortValue1, expr.shortValue2) + "." +
			resolver.ResolveLibTypeMemberName(expr.shortValue1, expr.shortValue2, expr.intValue1);
	case ExprKind::Variable:
		return resolver.ResolveVariableReferenceName(expr.intValue1);
	case ExprKind::MethodPtr:
		return "&" + resolver.ResolveReferenceName(expr.intValue1, "function");
	case ExprKind::ArrayLiteral:
		return "{ " + RenderExprList(expr.items, resolver) + " }";
	case ExprKind::AccessArray:
		return (expr.target == nullptr ? std::string() : RenderExpr(*expr.target, resolver)) +
			" [" +
			(expr.extra == nullptr ? std::string() : RenderExpr(*expr.extra, resolver)) +
			"]";
	case ExprKind::AccessMember: {
		const Expr* ownerExpression = expr.target.get();
		while (ownerExpression && ownerExpression->kind == ExprKind::AccessArray)
			ownerExpression = ownerExpression->target.get();
		if (expr.shortValue1 == -2 && ownerExpression &&
			(ownerExpression->kind == ExprKind::Variable || ownerExpression->kind == ExprKind::AccessMember))
			resolver.HintReferenceType(ownerExpression->intValue1, expr.intValue2);
		std::string prefix;
		if (expr.target != nullptr) {
			const bool omitTarget =
				expr.target->kind == ExprKind::Variable &&
				epl_system_id::GetType(expr.target->intValue1) == epl_system_id::kTypeFormSelf;
			if (!omitTarget) {
				prefix = RenderExpr(*expr.target, resolver) + ".";
			}
		}
		if (expr.shortValue1 == -2) {
			if (epl_system_id::GetType(expr.intValue2) == epl_system_id::kTypeForm &&
				(static_cast<std::uint32_t>(expr.intValue1) & 0xFF000000u) == 0) {
				return prefix + resolver.ResolveLibTypeMemberName(0, 0, expr.intValue1 - 1);
			}
			return prefix + resolver.ResolveReferenceName(expr.intValue1, "member", expr.intValue2, -2,
				expr.target && expr.target->kind == ExprKind::Variable &&
				resolver.HasChangedVariableType(expr.target->intValue1, expr.intValue2));
		}
		return prefix + resolver.ResolveLibTypeMemberName(expr.shortValue1, expr.intValue2, expr.intValue1, true);
	}
	case ExprKind::Call: {
		// 旧格式允许参数以尚未解析的源码保存（如省略参数和数字常量）。
		if (expr.shortValue1 == -1 && expr.intValue1 == 0) return NormalizeUnexaminedTextLiterals(expr.text);
		if (expr.target == nullptr && expr.shortValue1 == 0) {
			OperatorInfo operatorInfo = {};
			if (TryGetOperatorInfo(expr.intValue1, operatorInfo)) {
				const bool needBracket = operatorInfo.precedence > expectedLowestPrecedence;
				std::string text;
				if (needBracket) {
					text += "(";
				}
				if (operatorInfo.type == OperatorInfo::Type::Unary) {
					text += !expr.items.empty() && expr.items[0] != nullptr &&
						expr.items[0]->kind == ExprKind::Number ? "-" : operatorInfo.text;
					if (!expr.items.empty() && expr.items[0] != nullptr) {
						text += RenderExpr(*expr.items[0], resolver, operatorInfo.precedence);
					}
				}
				else if (expr.items.empty()) {
					text += " ";
					text += operatorInfo.text;
					text += " ";
				}
				else {
					text += RenderExpr(*expr.items[0], resolver, operatorInfo.precedence);
					text += " ";
					text += operatorInfo.text;
					text += " ";
					if (expr.items.size() >= 2 && expr.items[1] != nullptr) {
						text += RenderExpr(*expr.items[1], resolver, operatorInfo.precedence - 1);
						for (size_t i = 2; i < expr.items.size(); ++i) {
							text += " ";
							text += operatorInfo.text;
							text += " ";
							text += expr.items[i] == nullptr ? std::string() : RenderExpr(*expr.items[i], resolver, operatorInfo.precedence - 1);
						}
					}
				}
				if (needBracket) {
					text += ")";
				}
				return text;
			}
		}

		std::string text;
		if (expr.target != nullptr) {
			text += RenderExpr(*expr.target, resolver);
			text += ".";
		}
		if (expr.flagValue && expr.shortValue1 == -2) {
			std::string ownerName;
			if (resolver.TryGetMethodOwnerName(expr.intValue1, ownerName) && !ownerName.empty()) {
				text += ownerName + ".";
			}
		}
		text += (expr.shortValue1 == -2 || expr.shortValue1 == -3)
			? resolver.ResolveReferenceName(expr.intValue1, "function", 0, expr.shortValue1,
				expr.target && (expr.target->kind == ExprKind::Variable || expr.target->kind == ExprKind::AccessMember) &&
				resolver.NeedsNativeMethodBinding(expr.target->intValue1))
			: expr.target && (expr.target->kind == ExprKind::Variable || expr.target->kind == ExprKind::AccessMember) &&
				resolver.NeedsNativeMethodBinding(expr.target->intValue1)
				? resolver.ResolveNativeLibraryReference(expr.shortValue1, expr.intValue1, expr.items.size())
				: resolver.ResolveLibCmdName(expr.shortValue1, expr.intValue1, expr.target == nullptr, expr.items.size());
		text += " (" + RenderExprList(expr.items, resolver) + ")";
		return text;
	}
	}

	return std::string();
}

bool ParseParamList(ByteReader& reader, std::vector<std::unique_ptr<Expr>>& outItems, std::string* outError)
{
	outItems.clear();
	while (true) {
		std::unique_ptr<Expr> item;
		if (!ParseExpression(reader, item, outError)) {
			return false;
		}
		if (item != nullptr && item->kind == ExprKind::ParamListEnd) {
			return true;
		}
		outItems.push_back(std::move(item));
	}
}

bool ParseCallExpressionWithoutType(
	ByteReader& reader,
	std::unique_ptr<Expr>& outExpr,
	std::string* outUnexaminedCode,
	std::string* outComment,
	bool* outMask,
	std::string* outError)
{
	outExpr = std::make_unique<Expr>();
	outExpr->kind = ExprKind::Call;

	std::int16_t flag = 0;
	std::string unexaminedCode;
	std::string comment;
	bool unexaminedIsNull = false;
	bool commentIsNull = false;
	if (!reader.ReadI32(outExpr->intValue1) ||
		!reader.ReadI16(outExpr->shortValue1) ||
		!reader.ReadI16(flag) ||
		!reader.ReadBStr(unexaminedCode, unexaminedIsNull) ||
		!reader.ReadBStr(comment, commentIsNull)) {
		if (outError != nullptr) {
			*outError = "call_expression_read_failed";
		}
		return false;
	}

	outExpr->commentPresent = !commentIsNull;
	outExpr->text = unexaminedIsNull ? std::string() : unexaminedCode;
	outExpr->flagValue = (flag & 0x10) != 0;
	outExpr->unexamined = (flag & 0x40) != 0;
	if (outMask != nullptr) {
		*outMask = (flag & 0x20) != 0;
	}

	if (outUnexaminedCode != nullptr) {
		if (!unexaminedIsNull) {
			const size_t nullPos = unexaminedCode.find('\0');
			if (nullPos != std::string::npos) {
				unexaminedCode.erase(nullPos);
			}
			if (unexaminedCode.empty()) {
				unexaminedIsNull = true;
			}
		}
		*outUnexaminedCode = unexaminedIsNull ? std::string() : unexaminedCode;
	}
	if (outComment != nullptr) {
		if (!commentIsNull) {
			const size_t nullPos = comment.find('\0');
			if (nullPos != std::string::npos) {
				comment.erase(nullPos);
			}
			if (comment.empty()) {
				commentIsNull = true;
			}
		}
		*outComment = commentIsNull ? std::string() : comment;
	}

	if (!reader.eof()) {
		std::uint8_t marker = 0;
		if (!reader.ReadU8(marker)) {
			if (outError != nullptr) {
				*outError = "call_expression_marker_read_failed";
			}
			return false;
		}
		if (marker == 0x38) {
			if (!reader.SetPosition(reader.position() - 1) ||
				!ParseExpression(reader, outExpr->target, outError) ||
				!ParseParamList(reader, outExpr->items, outError)) {
				return false;
			}
		}
		else if (marker == 0x36) {
			if (!ParseParamList(reader, outExpr->items, outError)) {
				return false;
			}
		}
		else {
			if (outError != nullptr) {
				std::ostringstream stream;
				stream << "call_expression_marker_invalid@0x"
					<< std::hex << std::uppercase
					<< (reader.position() == 0 ? 0 : reader.position() - 1)
					<< ":marker=0x"
					<< std::setw(2) << std::setfill('0')
					<< static_cast<unsigned int>(marker)
					<< "|ctx=" << BuildReaderHexContext(reader, reader.position() == 0 ? 0 : reader.position() - 1);
				*outError = stream.str();
			}
			return false;
		}
	}

	return true;
}

bool ParseExpression(ByteReader& reader, std::unique_ptr<Expr>& outExpr, std::string* outError, bool parseMember)
{
	outExpr.reset();

	std::uint8_t type = 0;
	while (true) {
		if (!reader.ReadU8(type)) {
			if (outError != nullptr) {
				*outError = "expression_type_read_failed";
			}
			return false;
		}
		if (type != 0x1D && type != 0x37) {
			break;
		}
	}

	auto expr = std::make_unique<Expr>();
	switch (type) {
	case 0x01:
		expr->kind = ExprKind::ParamListEnd;
		break;
	case 0x16:
		expr->kind = ExprKind::DefaultValue;
		break;
	case 0x17:
		expr->kind = ExprKind::Number;
		if (!reader.ReadDouble(expr->numberValue)) {
			if (outError != nullptr) {
				*outError = "number_literal_read_failed";
			}
			return false;
		}
		break;
	case 0x18: {
		std::int16_t raw = 0;
		expr->kind = ExprKind::Bool;
		if (!reader.ReadI16(raw)) {
			if (outError != nullptr) {
				*outError = "bool_literal_read_failed";
			}
			return false;
		}
		expr->boolValue = raw != 0;
		break;
	}
	case 0x19:
		expr->kind = ExprKind::Date;
		if (!reader.ReadDouble(expr->numberValue)) {
			if (outError != nullptr) {
				*outError = "date_literal_read_failed";
			}
			return false;
		}
		break;
	case 0x1A: {
		bool isNull = false;
		expr->kind = ExprKind::String;
		if (!reader.ReadBStr(expr->text, isNull)) {
			if (outError != nullptr) {
				*outError = "string_literal_read_failed";
			}
			return false;
		}
		if (isNull) {
			expr->text.clear();
		}
		break;
	}
	case 0x1B:
		expr->kind = ExprKind::Constant;
		expr->shortValue1 = -2;
		if (!reader.ReadI32(expr->intValue1)) {
			if (outError != nullptr) {
				*outError = "constant_read_failed";
			}
			return false;
		}
		break;
	case 0x1C:
		expr->kind = ExprKind::Constant;
		if (!reader.ReadI16(expr->shortValue1) || !reader.ReadI16(expr->shortValue2)) {
			if (outError != nullptr) {
				*outError = "lib_constant_read_failed";
			}
			return false;
		}
		expr->shortValue1 = static_cast<std::int16_t>(expr->shortValue1 - 1);
		expr->intValue1 = static_cast<std::int32_t>(expr->shortValue2 - 1);
		break;
	case 0x1E:
		expr->kind = ExprKind::MethodPtr;
		if (!reader.ReadI32(expr->intValue1)) {
			if (outError != nullptr) {
				*outError = "method_ptr_read_failed";
			}
			return false;
		}
		break;
	case 0x1F:
		expr->kind = ExprKind::ArrayLiteral;
		while (true) {
			std::unique_ptr<Expr> item;
			if (!ParseExpression(reader, item, outError)) {
				return false;
			}
			if (item != nullptr && item->kind == ExprKind::ArrayLiteralEnd) {
				break;
			}
			expr->items.push_back(std::move(item));
		}
		break;
	case 0x20:
		expr->kind = ExprKind::ArrayLiteralEnd;
		break;
	case 0x21: {
		std::unique_ptr<Expr> callExpr;
		if (!ParseCallExpressionWithoutType(reader, callExpr, nullptr, nullptr, nullptr, outError) || callExpr == nullptr) {
			return false;
		}
		expr = std::move(callExpr);
		break;
	}
	case 0x23:
		expr->kind = ExprKind::EnumConstant;
		if (!reader.ReadI16(expr->shortValue2) ||
			!reader.ReadI16(expr->shortValue1) ||
			!reader.ReadI32(expr->intValue1)) {
			if (outError != nullptr) {
				*outError = "enum_constant_read_failed";
			}
			return false;
		}
		expr->shortValue1 = static_cast<std::int16_t>(expr->shortValue1 - 1);
		expr->shortValue2 = static_cast<std::int16_t>(expr->shortValue2 - 1);
		expr->intValue1 -= 1;
		break;
	case 0x38:
		expr->kind = ExprKind::Variable;
		if (!reader.ReadI32(expr->intValue1)) {
			if (outError != nullptr) {
				*outError = "variable_read_failed";
			}
			return false;
		}
		if (expr->intValue1 == epl_system_id::kIdNaV) {
			std::uint8_t marker = 0;
			if (!reader.ReadU8(marker) || marker != 0x3A) {
				if (outError != nullptr) {
					*outError = "nav_expression_invalid";
				}
				return false;
			}
			if (!ParseExpression(reader, expr, outError, false)) {
				return false;
			}
		}
		break;
	case 0x3B:
		expr->kind = ExprKind::Number;
		if (!reader.ReadI32(expr->intValue1)) {
			if (outError != nullptr) {
				*outError = "int_number_read_failed";
			}
			return false;
		}
		expr->numberValue = static_cast<double>(expr->intValue1);
		break;
	default:
		if (outError != nullptr) {
			std::ostringstream stream;
			stream << "unknown_expression_type_"
				<< std::hex << std::uppercase << static_cast<int>(type)
				<< "@0x" << reader.position() - 1
				<< "|ctx=" << BuildReaderHexContext(reader, reader.position() - 1);
			*outError = stream.str();
		}
		return false;
	}

	// 0x38 的成员链自带 0x37 结束符，下标内也必须完整解析，不能并入外层链。
	if (!parseMember && type != 0x38) {
		outExpr = std::move(expr);
		return true;
	}

	const bool allowMemberChain =
		expr->kind == ExprKind::Variable ||
		expr->kind == ExprKind::Call ||
		expr->kind == ExprKind::AccessMember ||
		expr->kind == ExprKind::AccessArray;
	while (allowMemberChain && !reader.eof()) {
		std::uint8_t nextType = 0;
		if (!reader.PeekU8(nextType)) {
			break;
		}
		if (nextType == 0x39) {
			reader.ReadU8(nextType);
			auto wrapper = std::make_unique<Expr>();
			wrapper->kind = ExprKind::AccessMember;
			wrapper->target = std::move(expr);
			if (!reader.ReadI32(wrapper->intValue1) || !reader.ReadI32(wrapper->intValue2)) {
				if (outError != nullptr) {
					*outError = "member_expression_read_failed";
				}
				return false;
			}
			if (epl_system_id::IsLibDataType(wrapper->intValue2)) {
				std::int16_t libId = 0;
				std::int16_t typeId = 0;
				epl_system_id::DecomposeLibDataTypeId(wrapper->intValue2, libId, typeId);
				wrapper->shortValue1 = libId;
				wrapper->intValue2 = typeId;
				wrapper->intValue1 -= 1;
			}
			else {
				wrapper->shortValue1 = -2;
			}
			expr = std::move(wrapper);
			continue;
		}
		if (nextType == 0x3A) {
			reader.ReadU8(nextType);
			auto wrapper = std::make_unique<Expr>();
			wrapper->kind = ExprKind::AccessArray;
			wrapper->target = std::move(expr);
			if (!ParseExpression(reader, wrapper->extra, outError, false)) {
				return false;
			}
			expr = std::move(wrapper);
			continue;
		}
		if (nextType == 0x37) {
			if (type == 0x38) {
				reader.ReadU8(nextType);
			}
			break;
		}
		break;
	}

	outExpr = std::move(expr);
	return true;
}

bool ReadExpectedMarker(ByteReader& reader, std::uint8_t expected, const char* errorCode, std::string* outError)
{
	std::uint8_t marker = 0;
	if (!reader.ReadU8(marker) || marker != expected) {
		if (outError != nullptr) {
			std::ostringstream stream;
			stream << errorCode << "@0x" << std::hex << std::uppercase
				<< (reader.position() == 0 ? 0 : reader.position() - 1)
				<< ":expected=0x" << static_cast<int>(expected)
				<< ",actual=";
			if (reader.position() == 0 && marker == 0) {
				stream << "eof";
			}
			else {
				stream << "0x" << static_cast<int>(marker);
			}
			*outError = stream.str();
		}
		return false;
	}
	return true;
}

std::int32_t GetCallMethodId(const std::unique_ptr<Expr>& expr)
{
	return expr != nullptr && expr->kind == ExprKind::Call ? expr->intValue1 : -1;
}

bool ParseStatementBlock(
	ByteReader& reader,
	std::unique_ptr<StatementBlock>& outBlock,
	std::string* outError,
	const bool stopOnLoopTailCall)
{
	outBlock = std::make_unique<StatementBlock>();

	static const std::array<std::uint8_t, 14> kKnownTypes = {
		0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71
	};

	while (!reader.eof()) {
		std::uint8_t type = 0;
		do {
			if (reader.eof()) {
				return true;
			}
			if (!reader.ReadU8(type)) {
				if (outError != nullptr) {
					*outError = "statement_type_read_failed";
				}
				return false;
			}
		} while (std::find(kKnownTypes.begin(), kKnownTypes.end(), type) == kKnownTypes.end());

		if (type == 0x50 || type == 0x51 || type == 0x52 || type == 0x53 || type == 0x54 || type == 0x6F) {
			return reader.SetPosition(reader.position() - 1);
		}
		if (type == 0x71 && stopOnLoopTailCall) {
			const size_t rewindPos = reader.position() - 1;
			const size_t afterTypePos = reader.position();
			std::unique_ptr<Expr> probeExpr;
			std::string ignoredCode;
			std::string ignoredComment;
			bool ignoredMask = false;
			std::string probeError;
			if (ParseCallExpressionWithoutType(reader, probeExpr, &ignoredCode, &ignoredComment, &ignoredMask, &probeError)) {
				const std::int32_t methodId = GetCallMethodId(probeExpr);
				if (methodId == 4 || methodId == 6 || methodId == 8 || methodId == 10) {
					if (!reader.SetPosition(rewindPos)) {
						if (outError != nullptr) {
							*outError = "statement_rewind_failed_after_tail_probe";
						}
						return false;
					}
					return true;
				}
				if (!reader.SetPosition(afterTypePos)) {
					if (outError != nullptr) {
						*outError = "statement_restore_failed_after_tail_probe";
					}
					return false;
				}
			}
			else {
				if (!reader.SetPosition(afterTypePos)) {
					if (outError != nullptr) {
						*outError = "statement_restore_failed_after_tail_probe_error";
					}
					return false;
				}
			}
		}
		if (type == 0x55) {
			continue;
		}

		if (type == 0x6D) {
			Statement statement;
			statement.kind = StatementKind::SwitchBlock;
			if (!ReadExpectedMarker(reader, 0x6E, "switch_first_case_missing", outError)) {
				return false;
			}

			std::uint8_t nextMarker = 0;
			while (true) {
				SwitchCase caseInfo;
				std::unique_ptr<Expr> callExpr;
				if (!ParseCallExpressionWithoutType(reader, callExpr, &caseInfo.unexaminedCode, &caseInfo.comment, &caseInfo.mask, outError)) {
					return false;
				}
				caseInfo.commentPresent = callExpr != nullptr && callExpr->commentPresent;
				if (callExpr != nullptr && !callExpr->items.empty()) {
					caseInfo.condition = std::move(callExpr->items.front());
				}
				if (!ParseStatementBlock(reader, caseInfo.block, outError, false)) {
					return false;
				}
				statement.switchCases.push_back(std::move(caseInfo));
				if (!ReadExpectedMarker(reader, 0x53, "switch_case_end_missing", outError)) {
					return false;
				}
				if (!reader.ReadU8(nextMarker)) {
					if (outError != nullptr) {
						*outError = "switch_next_marker_read_failed";
					}
					return false;
				}
				if (nextMarker != 0x6E) {
					break;
				}
			}
			if (nextMarker != 0x6F) {
				if (outError != nullptr) {
					*outError = "switch_default_missing";
				}
				return false;
			}
			if (!ParseStatementBlock(reader, statement.defaultBlock, outError, false) ||
				!ReadExpectedMarker(reader, 0x54, "switch_end_missing", outError) ||
				!ReadExpectedMarker(reader, 0x74, "switch_tail_marker_missing", outError)) {
				return false;
			}
			outBlock->items.push_back(std::move(statement));
			continue;
		}

		std::unique_ptr<Expr> callExpr;
		std::string unexaminedCode;
		std::string comment;
		bool mask = false;
		if (!ParseCallExpressionWithoutType(reader, callExpr, &unexaminedCode, &comment, &mask, outError)) {
			return false;
		}

		if (type == 0x70) {
			std::unique_ptr<StatementBlock> loopBody;
			if (!ParseStatementBlock(reader, loopBody, outError, true) ||
				!ReadExpectedMarker(reader, 0x71, "loop_end_call_missing", outError)) {
				return false;
			}

			std::unique_ptr<Expr> endCallExpr;
			std::string endUnexaminedCode;
			std::string endComment;
			bool endMask = false;
			if (!ParseCallExpressionWithoutType(reader, endCallExpr, &endUnexaminedCode, &endComment, &endMask, outError)) {
				return false;
			}

			Statement statement;
			statement.mask = mask;
			statement.maskOnEnd = endMask;
			statement.commentPresent = callExpr != nullptr && callExpr->commentPresent;
			statement.endCommentPresent = endCallExpr != nullptr && endCallExpr->commentPresent;
			statement.comment = std::move(comment);
			statement.commentOnEnd = std::move(endComment);
			statement.unexaminedCode = std::move(unexaminedCode);
			statement.block = std::move(loopBody);

			switch (GetCallMethodId(callExpr)) {
			case 3:
				statement.kind = StatementKind::WhileLoop;
				if (!callExpr->items.empty()) {
					statement.condition = std::move(callExpr->items.front());
				}
				break;
			case 5:
				statement.kind = StatementKind::DoWhileLoop;
				statement.unexaminedCode = std::move(endUnexaminedCode);
				if (endCallExpr != nullptr && !endCallExpr->items.empty()) {
					statement.condition = std::move(endCallExpr->items.front());
				}
				break;
			case 7:
				statement.kind = StatementKind::CounterLoop;
				if (!callExpr->items.empty()) {
					statement.condition = std::move(callExpr->items[0]);
				}
				if (callExpr->items.size() >= 2) {
					statement.expr2 = std::move(callExpr->items[1]);
				}
				break;
			case 9:
				statement.kind = StatementKind::ForLoop;
				if (!callExpr->items.empty()) {
					statement.condition = std::move(callExpr->items[0]);
				}
				if (callExpr->items.size() >= 2) {
					statement.expr2 = std::move(callExpr->items[1]);
				}
				if (callExpr->items.size() >= 3) {
					statement.expr3 = std::move(callExpr->items[2]);
				}
				if (callExpr->items.size() >= 4) {
					statement.expr4 = std::move(callExpr->items[3]);
				}
				break;
			default:
				if (outError != nullptr) {
					*outError = "unknown_loop_type";
				}
				return false;
			}
			outBlock->items.push_back(std::move(statement));
			continue;
		}

		if (type == 0x6C) {
			Statement statement;
			statement.kind = StatementKind::IfTrue;
			statement.commentPresent = callExpr != nullptr && callExpr->commentPresent;
			statement.mask = mask;
			statement.comment = std::move(comment);
			statement.unexaminedCode = std::move(unexaminedCode);
			if (callExpr != nullptr && !callExpr->items.empty()) {
				statement.condition = std::move(callExpr->items.front());
			}
			if (!ParseStatementBlock(reader, statement.block, outError, false) ||
				!ReadExpectedMarker(reader, 0x52, "if_true_end_missing", outError) ||
				!ReadExpectedMarker(reader, 0x73, "if_true_tail_marker_missing", outError)) {
				return false;
			}
			outBlock->items.push_back(std::move(statement));
			continue;
		}

		if (type == 0x6B) {
			Statement statement;
			statement.kind = StatementKind::IfElse;
			statement.commentPresent = callExpr != nullptr && callExpr->commentPresent;
			statement.mask = mask;
			statement.comment = std::move(comment);
			statement.unexaminedCode = std::move(unexaminedCode);
			if (callExpr != nullptr && !callExpr->items.empty()) {
				statement.condition = std::move(callExpr->items.front());
			}
			if (!ParseStatementBlock(reader, statement.block, outError, false) ||
				!ReadExpectedMarker(reader, 0x50, "if_else_marker_missing", outError) ||
				!ParseStatementBlock(reader, statement.elseBlock, outError, false) ||
				!ReadExpectedMarker(reader, 0x51, "if_end_missing", outError) ||
				!ReadExpectedMarker(reader, 0x72, "if_tail_marker_missing", outError)) {
				return false;
			}
			outBlock->items.push_back(std::move(statement));
			continue;
		}

		if (type == 0x6A) {
			Statement statement;
			statement.commentPresent = callExpr != nullptr && callExpr->commentPresent;
			statement.mask = mask;
			statement.comment = std::move(comment);
			if (!unexaminedCode.empty() && callExpr != nullptr && callExpr->shortValue1 == -1 && !callExpr->unexamined &&
				callExpr->intValue1 == 0 && !mask) {
				// 原生纯注释保存在未分析文本槽位，不能当作可执行源码输出。
				statement.kind = StatementKind::Expression;
				statement.comment = std::move(unexaminedCode);
			}
			else if (!unexaminedCode.empty()) {
				statement.kind = StatementKind::Unexamined;
				statement.unexaminedCode = std::move(unexaminedCode);
			}
			else {
				statement.kind = StatementKind::Expression;
				if (callExpr != nullptr && callExpr->shortValue1 != -1) {
					statement.expression = std::move(callExpr);
				}
			}
			outBlock->items.push_back(std::move(statement));
			continue;
		}

		if (outError != nullptr) {
			std::ostringstream stream;
			stream << "statement_type_not_supported@0x"
				<< std::hex << std::uppercase
				<< (reader.position() == 0 ? 0 : reader.position() - 1)
				<< ":type=0x" << static_cast<int>(type);
			*outError = stream.str();
		}
		return false;
	}

	return true;
}

void AppendStatementLines(const StatementBlock& block, SymbolResolver& resolver, int indent, std::vector<std::string>& outLines)
{
	const auto appendControlLine = [&](int depth, std::string line) {
		// 只转换语法树中的流程节点，普通注释中相同文字不参与转换。
		if (line.starts_with("' .")) {
			if (line.starts_with("' .判断开始 ("))
				line = ".判断开始断 (" + line.substr(std::string_view("' .判断开始 (").size());
			else line = ".' " + line.substr(3);
		}
		AppendRenderedBodyLine(outLines, depth, line);
	};
	for (const auto& statement : block.items) {
		const std::string renderedCode = statement.mask ? statement.unexaminedCode
			: NormalizeUnexaminedTextLiterals(statement.unexaminedCode);
		switch (statement.kind) {
		case StatementKind::Expression: {
			std::string line;
			if (statement.mask) {
				line += statement.expression && !resolver.IsIdeDisplay() ? ".' " : "' ";
			}
			if (statement.expression != nullptr) {
				line += RenderExpr(*statement.expression, resolver);
			}
			if (statement.commentPresent || !statement.comment.empty()) {
				line += statement.expression == nullptr ? "' " : "  ' ";
				line += statement.comment;
			}
			AppendRenderedBodyLine(outLines, indent, line);
			break;
		}
		case StatementKind::Unexamined: {
			std::string line;
			if (statement.mask) {
				line += "' ";
			}
			line += renderedCode;
			AppendRenderedBodyLine(outLines, indent, line);
			break;
		}
		case StatementKind::IfTrue: {
			std::string line;
			if (statement.mask) {
				line += "' ";
			}
			line += statement.unexaminedCode.empty()
				? ".如果真 (" + (statement.condition == nullptr ? std::string() : RenderExpr(*statement.condition, resolver)) + ")"
				: "." + renderedCode;
			if (statement.commentPresent || !statement.comment.empty()) {
				line += "  ' " + statement.comment;
			}
			appendControlLine(indent, line);
			if (statement.block != nullptr) {
				AppendStatementLines(*statement.block, resolver, indent + 1, outLines);
			}
			appendControlLine(indent, (statement.mask && !resolver.IsIdeDisplay() ? "' " : "") + std::string(".如果真结束"));
			break;
		}
		case StatementKind::IfElse: {
			std::string line;
			if (statement.mask) {
				line += "' ";
			}
			line += statement.unexaminedCode.empty()
				? ".如果 (" + (statement.condition == nullptr ? std::string() : RenderExpr(*statement.condition, resolver)) + ")"
				: "." + renderedCode;
			if (statement.commentPresent || !statement.comment.empty()) {
				line += "  ' " + statement.comment;
			}
			appendControlLine(indent, line);
			if (statement.block != nullptr) {
				AppendStatementLines(*statement.block, resolver, indent + 1, outLines);
			}
			appendControlLine(indent, (statement.mask && !resolver.IsIdeDisplay() ? "' " : "") + std::string(".否则"));
			if (statement.elseBlock != nullptr) {
				AppendStatementLines(*statement.elseBlock, resolver, indent + 1, outLines);
			}
			appendControlLine(indent, (statement.mask && !resolver.IsIdeDisplay() ? "' " : "") + std::string(".如果结束"));
			break;
		}
		case StatementKind::WhileLoop: {
			std::string line;
			if (statement.mask) {
				line += "' ";
			}
			line += statement.unexaminedCode.empty()
				? ".判断循环首 (" + (statement.condition == nullptr ? std::string() : RenderExpr(*statement.condition, resolver)) + ")"
				: "." + renderedCode;
			if (statement.commentPresent || !statement.comment.empty()) {
				line += "  ' " + statement.comment;
			}
			appendControlLine(indent, line);
			if (statement.block != nullptr) {
				AppendStatementLines(*statement.block, resolver, indent + 1, outLines);
			}
			std::string endLine;
			if (statement.maskOnEnd) {
				endLine += "' ";
			}
			endLine += ".判断循环尾 ()";
			if (statement.endCommentPresent || !statement.commentOnEnd.empty()) {
				endLine += "  ' " + statement.commentOnEnd;
			}
			appendControlLine(indent, endLine);
			break;
		}
		case StatementKind::DoWhileLoop: {
			std::string line;
			if (statement.mask) {
				line += "' ";
			}
			line += ".循环判断首 ()";
			if (statement.commentPresent || !statement.comment.empty()) {
				line += "  ' " + statement.comment;
			}
			appendControlLine(indent, line);
			if (statement.block != nullptr) {
				AppendStatementLines(*statement.block, resolver, indent + 1, outLines);
			}
			std::string endLine;
			if (statement.maskOnEnd) {
				endLine += "' ";
			}
			endLine += statement.unexaminedCode.empty()
				? ".循环判断尾 (" + (statement.condition == nullptr ? std::string() : RenderExpr(*statement.condition, resolver)) + ")"
				: "." + renderedCode;
			if (statement.endCommentPresent || !statement.commentOnEnd.empty()) {
				endLine += "  ' " + statement.commentOnEnd;
			}
			appendControlLine(indent, endLine);
			break;
		}
		case StatementKind::CounterLoop: {
			std::string line;
			if (statement.mask) {
				line += "' ";
			}
			line += statement.unexaminedCode.empty()
				? ".计次循环首 (" +
					(statement.condition == nullptr ? std::string() : RenderExpr(*statement.condition, resolver)) +
					", " +
					(statement.expr2 == nullptr ? std::string() : RenderExpr(*statement.expr2, resolver)) +
					")"
				: "." + renderedCode;
			if (statement.commentPresent || !statement.comment.empty()) {
				line += "  ' " + statement.comment;
			}
			appendControlLine(indent, line);
			if (statement.block != nullptr) {
				AppendStatementLines(*statement.block, resolver, indent + 1, outLines);
			}
			std::string endLine;
			if (statement.maskOnEnd) {
				endLine += "' ";
			}
			endLine += ".计次循环尾 ()";
			if (statement.endCommentPresent || !statement.commentOnEnd.empty()) {
				endLine += "  ' " + statement.commentOnEnd;
			}
			appendControlLine(indent, endLine);
			break;
		}
		case StatementKind::ForLoop: {
			std::string line;
			if (statement.mask) {
				line += "' ";
			}
			line += statement.unexaminedCode.empty()
				? ".变量循环首 (" +
					(statement.condition == nullptr ? std::string() : RenderExpr(*statement.condition, resolver)) +
					", " +
					(statement.expr2 == nullptr ? std::string() : RenderExpr(*statement.expr2, resolver)) +
					", " +
					(statement.expr3 == nullptr ? std::string() : RenderExpr(*statement.expr3, resolver)) +
					", " +
					(statement.expr4 == nullptr ? std::string() : RenderExpr(*statement.expr4, resolver)) +
					")"
				: "." + renderedCode;
			if (statement.commentPresent || !statement.comment.empty()) {
				line += "  ' " + statement.comment;
			}
			appendControlLine(indent, line);
			if (statement.block != nullptr) {
				AppendStatementLines(*statement.block, resolver, indent + 1, outLines);
			}
			std::string endLine;
			if (statement.maskOnEnd) {
				endLine += "' ";
			}
			endLine += ".变量循环尾 ()";
			if (statement.endCommentPresent || !statement.commentOnEnd.empty()) {
				endLine += "  ' " + statement.commentOnEnd;
			}
			appendControlLine(indent, endLine);
			break;
		}
		case StatementKind::SwitchBlock: {
			if (statement.switchCases.empty()) {
				break;
			}
			for (size_t i = 0; i < statement.switchCases.size(); ++i) {
				const auto& caseItem = statement.switchCases[i];
				const std::string renderedCaseCode = caseItem.mask ? caseItem.unexaminedCode
					: NormalizeUnexaminedTextLiterals(caseItem.unexaminedCode);
				std::string line;
				if (caseItem.mask) {
					line += "' ";
				}
				if (caseItem.unexaminedCode.empty()) {
					line += i == 0 ? ".判断开始 (" : ".判断 (";
					line += caseItem.condition == nullptr ? std::string() : RenderExpr(*caseItem.condition, resolver);
					line += ")";
				}
				else if (i == 0) {
					line += ".判断开始";
					std::string suffix = renderedCaseCode;
					if (suffix.rfind("判断", 0) == 0) {
						suffix.erase(0, std::string("判断").size());
					}
					line += suffix;
				}
				else {
					line += "." + renderedCaseCode;
				}
				if (caseItem.commentPresent || !caseItem.comment.empty()) {
					line += "  ' " + caseItem.comment;
				}
				appendControlLine(indent, line);
				if (caseItem.block != nullptr) {
					AppendStatementLines(*caseItem.block, resolver, indent + 1, outLines);
				}
			}
			appendControlLine(indent, (statement.switchCases[0].mask && !resolver.IsIdeDisplay() ? "' " : "") + std::string(".默认"));
			if (statement.defaultBlock != nullptr) {
				AppendStatementLines(*statement.defaultBlock, resolver, indent + 1, outLines);
			}
			appendControlLine(indent, (statement.switchCases[0].mask && !resolver.IsIdeDisplay() ? "' " : "") + std::string(".判断结束"));
			break;
		}
		}
	}
}

bool TryParseFunctionBody(
	const std::vector<std::uint8_t>& expressionData,
	size_t start,
	std::unique_ptr<StatementBlock>& block,
	std::string* outError)
{
	ByteReader reader(expressionData);
	if (!reader.SetPosition(start)) return false;
	std::string parseError;
	if (!ParseStatementBlock(reader, block, &parseError, false) || block == nullptr) {
		if (outError != nullptr) {
			*outError = parseError.empty() ? "function_body_parse_failed" : parseError;
		}
		return false;
	}
	if (reader.position() != expressionData.size()) {
		if (outError != nullptr) {
			std::ostringstream stream;
			stream << "function_body_trailing_bytes@0x" << std::hex << std::uppercase
				<< reader.position();
			if (reader.position() < expressionData.size()) {
				stream << ":next=0x"
					<< std::setw(2) << std::setfill('0')
					<< static_cast<int>(expressionData[reader.position()]);
			}
			*outError = stream.str();
		}
		return false;
	}
	return true;
}

bool TryRenderFunctionBody(const FunctionInfo& functionInfo, SymbolResolver& resolver, std::vector<std::string>& outLines, std::string* outError)
{
	resolver.SetCurrentFunction(&functionInfo);
	outLines.clear();
	if (outError != nullptr) {
		outError->clear();
	}
	if (functionInfo.expressionData.empty()) {
		return true;
	}

	std::unique_ptr<StatementBlock> block;
	const auto& data = functionInfo.expressionData;
	if (!TryParseFunctionBody(data, 0, block, outError)) {
		// 旧语句残片可能被误读为结束标记。只有从头解析失败时才按第一行重试。
		std::int32_t firstLine = 0;
		if (!ByteReader(functionInfo.lineOffset).ReadI32(firstLine) || firstLine <= 0 ||
			static_cast<size_t>(firstLine) >= data.size()) return false;
		size_t start = static_cast<size_t>(firstLine);
		// “判断”的行偏移指向首个分支，块头还在前一个字节。
		if (data[start] == 0x6E && data[start - 1] == 0x6D) --start;
		if (start == 0 || !TryParseFunctionBody(data, start, block, nullptr) || block->items.empty())
			return false;
		if (outError != nullptr) outError->clear();
	}

	resolver.BeginBody(&outLines);
	AppendStatementLines(*block, resolver, 0, outLines);
	resolver.BeginBody(nullptr);
	return true;
}

bool IsProgramPagePublic(const ModuleSections& sections, std::int32_t pageId)
{
	for (const auto& item : sections.classPublicities) {
		if (item.classId == pageId) {
			return (item.flags & 0x1) != 0;
		}
	}
	return false;
}

void BuildProgramPages(
	const ModuleSections& sections,
	const AnonymousTypeHints& hints,
	const GenerateOptions& options,
	Document& outDocument,
	SymbolResolver& resolver)
{
	std::vector<EComDependencyRecord> dependencyRecords;
	(void)ParseEComDependencies(sections.ecomSectionBytes, dependencyRecords);
	TraceLine("BuildProgramPages begin");
	for (const auto& pageInfo : sections.program.codePages) {
		const auto functions = resolver.CollectPageFunctions(pageInfo);
		if (!ShouldKeepPage(sections, dependencyRecords, pageInfo, functions, options)) {
			continue;
		}
		const std::string logicalPageName = ResolveProgramPageLogicalName(sections.program, pageInfo, resolver);
		TraceLine("BuildProgramPages page=" + logicalPageName + " funcs=" + std::to_string(functions.size()));

		Page page;
		page.typeName = "程序集";
		page.name = logicalPageName;
		AppendLine(page, ".版本 2");
		for (const auto& item : outDocument.dependencies) {
			if (item.kind == DependencyKind::ELib &&
				!item.fileName.empty() &&
				!IsCoreSupportLibraryFileName(item.fileName)) {
				AppendLine(page, ".支持库 " + item.fileName);
			}
		}
		AppendLine(page, "");

		std::string baseClassName;
		if (pageInfo.baseClass == -1) {
			baseClassName = "<对象>";
		}
		if (pageInfo.baseClass != 0 && pageInfo.baseClass != -1) {
			baseClassName = TrimAsciiCopy(resolver.ResolveType(pageInfo.baseClass));
		}
		if (baseClassName == "窗口") {
			baseClassName.clear();
		}
		const std::vector<std::string> headerFields{
			page.name,
			baseClassName,
			IsProgramPagePublic(sections, pageInfo.header.dwId) ? "公开" : std::string(),
			pageInfo.comment,
		};
		AppendLine(page, BuildCommentedDefinitionLine("程序集", headerFields, pageInfo.baseClass == -1 ? 2 : 0));

		for (const auto& pageVar : pageInfo.pageVars) {
			AppendLine(page, BuildClassVariableLine(pageVar, resolver, &hints));
		}
		AppendLine(page, "");

		for (const auto* functionInfo : functions) {
			if (functionInfo == nullptr || !ShouldKeepFunction(sections, dependencyRecords, pageInfo, *functionInfo, options)) {
				continue;
			}
			const auto appendFailure = [&](const std::string& error) {
				TraceLine("BuildProgramPages body_parse_failed func=" + TrimAsciiCopy(functionInfo->name) + " error=" + error);
				page.nativeParseErrors.emplace(functionInfo->header.dwId, error);
				AppendLine(page, "");
				AppendLine(page, "' native_parse_failed: " + error);
			};
			try {
				AppendLine(page, BuildDefinitionLine(
					"子程序",
					{
						TrimAsciiCopy(resolver.ResolveUserName(functionInfo->header.dwId)),
						ResolveTypeWithHints(functionInfo->returnType, resolver, hints),
						(functionInfo->attr & 0x8) != 0 ? "公开" : std::string(),
						functionInfo->comment,
					}));

				for (const auto& param : functionInfo->params) {
					AppendLine(page, BuildMethodParameterLine(param, resolver, &hints));
				}

				for (const auto& local : functionInfo->locals) {
					AppendLine(page, BuildLocalVariableLine(local, resolver, &hints));
				}

				std::vector<std::string> bodyLines;
				std::string bodyError;
				if (TryRenderFunctionBody(*functionInfo, resolver, bodyLines, &bodyError)) {
					if (!bodyLines.empty()) {
						AppendLine(page, "");
						for (const auto& bodyLine : bodyLines) {
							AppendLine(page, bodyLine);
						}
					}
				}
				else {
					appendFailure(bodyError);
				}
			}
			catch (const std::exception& ex) {
				appendFailure(std::string("exception: ") + ex.what());
			}
			catch (...) {
				appendFailure("exception: unknown");
			}

			AppendLine(page, "");
		}

		outDocument.pages.push_back(std::move(page));
	}
	TraceLine("BuildProgramPages end count=" + std::to_string(outDocument.pages.size()));
}

void BuildGlobalPage(
	const ModuleSections& sections,
	const AnonymousTypeHints& hints,
	const GenerateOptions& options,
	Document& outDocument,
	SymbolResolver& resolver)
{
	if (sections.program.globals.empty()) {
		return;
	}

	std::vector<EComDependencyRecord> dependencyRecords;
	(void)ParseEComDependencies(sections.ecomSectionBytes, dependencyRecords);
	Page page;
	page.typeName = "全局变量";
	page.name = "全局变量";
	AppendLine(page, ".版本 2");
	AppendLine(page, "");
	for (const auto& item : sections.program.globals) {
		if (!options.includeImportedFunctions &&
			(IsGlobalHidden(item) || IsDependencyDefinedId(dependencyRecords, item.marker))) {
			continue;
		}
		AppendLine(page, BuildGlobalVariableLine(item, resolver, &hints));
	}
	if (page.lines.size() > 2) {
		outDocument.pages.push_back(std::move(page));
	}
}

void BuildStructPage(
	const ModuleSections& sections,
	const AnonymousTypeHints& hints,
	const GenerateOptions& options,
	Document& outDocument,
	SymbolResolver& resolver)
{
	if (sections.program.dataTypes.empty()) {
		return;
	}

	std::vector<EComDependencyRecord> dependencyRecords;
	(void)ParseEComDependencies(sections.ecomSectionBytes, dependencyRecords);
	Page page;
	page.typeName = "自定义数据类型";
	page.name = "自定义数据类型";
	AppendLine(page, ".版本 2");
	AppendLine(page, "");
	for (const auto& item : sections.program.dataTypes) {
		if ((IsTxt2EPlaceholderStruct(item) && !options.includeImportedFunctions) ||
			(!options.includeImportedFunctions &&
				(IsStructHidden(item) || IsDependencyDefinedId(dependencyRecords, item.header.dwId)))) {
			continue;
		}
		std::string typeName = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
		if (typeName.empty()) {
			if (const auto it = hints.localTypeAliases.find(item.header.dwId); it != hints.localTypeAliases.end()) {
				typeName = it->second;
			}
			else {
				typeName = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
			}
		}
		AppendLine(page, BuildDefinitionLine(
			"数据类型",
			{
				typeName,
				IsStructPublic(item) ? "公开" : std::string(),
				item.comment,
			}));
		for (const auto& member : item.members) {
			const std::string resolvedType = ResolveMemberTypeWithHints(member, typeName, resolver, hints);
			AppendLine(page, BuildStructMemberLine(member, resolvedType, resolver));
		}
		AppendLine(page, "");
	}
	if (page.lines.size() > 2) {
		outDocument.pages.push_back(std::move(page));
	}
}

void BuildDllPage(
	const ModuleSections& sections,
	const AnonymousTypeHints& hints,
	const GenerateOptions& options,
	Document& outDocument,
	SymbolResolver& resolver)
{
	if (sections.program.dlls.empty()) {
		return;
	}

	std::vector<EComDependencyRecord> dependencyRecords;
	(void)ParseEComDependencies(sections.ecomSectionBytes, dependencyRecords);
	Page page;
	page.typeName = "DLL命令";
	page.name = "Dll命令";
	AppendLine(page, ".版本 2");
	AppendLine(page, "");
	for (const auto& item : sections.program.dlls) {
		if (!options.includeImportedFunctions &&
			(IsDllHidden(item) || IsDependencyDefinedId(dependencyRecords, item.header.dwId))) {
			continue;
		}
		const std::string dllName = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
		AppendLine(page, BuildDefinitionLine(
			"DLL命令",
			{
				dllName,
				ResolveTypeWithHints(item.returnType, resolver, hints),
				QuoteIfNotEmpty(item.fileName),
				QuoteIfNotEmpty(item.commandName),
				(item.attr & 0x2) != 0 ? "公开" : std::string(),
				item.comment,
			}));
		for (const auto& param : item.params) {
			std::string typeText = ResolveDllParamTypeWithHints(param, dllName, resolver, hints);
			AppendLine(page, BuildDllParameterLine(param, typeText, resolver));
		}
		AppendLine(page, "");
	}
	if (page.lines.size() > 2) {
		outDocument.pages.push_back(std::move(page));
	}
}

void BuildConstantPage(const ModuleSections& sections, const GenerateOptions& options, Document& outDocument,
	SymbolResolver& resolver)
{
	std::vector<EComDependencyRecord> dependencyRecords;
	(void)ParseEComDependencies(sections.ecomSectionBytes, dependencyRecords);
	const bool hasValueConstants = std::any_of(
		sections.resources.constants.begin(),
		sections.resources.constants.end(),
		[&](const ConstantInfo& item) {
			return item.pageType == kConstPageValue &&
				(options.includeImportedFunctions ||
					(!IsConstantHidden(item) && !IsDependencyDefinedId(dependencyRecords, item.marker)));
		});
	if (!hasValueConstants) {
		return;
	}

	Page page;
	page.typeName = "常量资源";
	page.name = "常量表...";
	AppendLine(page, ".版本 2");
	AppendLine(page, "");
	for (const auto& item : sections.resources.constants) {
		if (item.pageType != kConstPageValue ||
			item.valueText == "<图片>" ||
			item.valueText == "<声音>" ||
			(!options.includeImportedFunctions &&
				(IsConstantHidden(item) || IsDependencyDefinedId(dependencyRecords, item.marker)))) {
			continue;
		}
		std::string valueText = item.valueText;
		if (StartsWithText(valueText, kTextLiteralLeftQuote) && EndsWithText(valueText, kTextLiteralRightQuote)) {
			valueText = BuildDumpTextLiteral(
				StripWrappedText(valueText, kTextLiteralLeftQuote, kTextLiteralRightQuote),
				item.longText);
		}
		else if (!valueText.empty() &&
			valueText.find_first_of("eE") != std::string::npos &&
			valueText.find_first_not_of("0123456789+-.eE") == std::string::npos) {
			try {
				valueText = FormatNumberLiteral(std::stod(valueText));
			}
			catch (...) {
			}
		}
		AppendLine(page, BuildDefinitionLine(
			"常量",
			{
				TrimAsciiCopy(resolver.ResolveUserName(item.marker)),
				Quote(valueText),
				(item.attr & 0x2) != 0 ? "公开" : std::string(),
				item.comment,
			}));
	}
	outDocument.pages.push_back(std::move(page));
}

std::string EscapeXmlAttribute(const std::string& text)
{
	std::string out;
	out.reserve(text.size());
	for (const unsigned char ch : text) {
		switch (ch) {
		case '&': out += "&amp;"; break;
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '"': out += "&quot;"; break;
		case '\'': out += "&apos;"; break;
		case '\r': out += "&#13;"; break;
		case '\n': out += "&#10;"; break;
		case '\t': out += "&#9;"; break;
		default: out.push_back(static_cast<char>(ch)); break;
		}
	}
	return out;
}

std::string EncodeBase64(const std::vector<std::uint8_t>& bytes)
{
	static constexpr char kBase64Table[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	if (bytes.empty()) {
		return std::string();
	}

	std::string out;
	out.reserve(((bytes.size() + 2) / 3) * 4);
	size_t index = 0;
	while (index + 3 <= bytes.size()) {
		const std::uint32_t value =
			(static_cast<std::uint32_t>(bytes[index]) << 16) |
			(static_cast<std::uint32_t>(bytes[index + 1]) << 8) |
			static_cast<std::uint32_t>(bytes[index + 2]);
		out.push_back(kBase64Table[(value >> 18) & 0x3F]);
		out.push_back(kBase64Table[(value >> 12) & 0x3F]);
		out.push_back(kBase64Table[(value >> 6) & 0x3F]);
		out.push_back(kBase64Table[value & 0x3F]);
		index += 3;
	}

	const size_t remaining = bytes.size() - index;
	if (remaining == 1) {
		const std::uint32_t value = static_cast<std::uint32_t>(bytes[index]) << 16;
		out.push_back(kBase64Table[(value >> 18) & 0x3F]);
		out.push_back(kBase64Table[(value >> 12) & 0x3F]);
		out.push_back('=');
		out.push_back('=');
	}
	else if (remaining == 2) {
		const std::uint32_t value =
			(static_cast<std::uint32_t>(bytes[index]) << 16) |
			(static_cast<std::uint32_t>(bytes[index + 1]) << 8);
		out.push_back(kBase64Table[(value >> 18) & 0x3F]);
		out.push_back(kBase64Table[(value >> 12) & 0x3F]);
		out.push_back(kBase64Table[(value >> 6) & 0x3F]);
		out.push_back('=');
	}
	return out;
}

std::string BoolToEText(bool value)
{
	return value ? "真" : "假";
}

bool IsLikelyXmlElementName(const std::string& name)
{
	if (name.empty()) {
		return false;
	}

	const unsigned char first = static_cast<unsigned char>(name.front());
	if (!(std::isalpha(first) != 0 || first == '_' || first == ':' || first >= 0x80)) {
		return false;
	}

	for (const unsigned char ch : name) {
		if (ch >= 0x80) {
			continue;
		}
		if (std::isalnum(ch) != 0 || ch == '_' || ch == '-' || ch == '.' || ch == ':') {
			continue;
		}
		return false;
	}
	return true;
}

std::string BuildFallbackFormElementXmlName(const FormInfo::ElementInfo& item)
{
	if (epl_system_id::IsLibDataType(item.dataType)) {
		std::int16_t libId = 0;
		std::int16_t typeId = 0;
		epl_system_id::DecomposeLibDataTypeId(item.dataType, libId, typeId);
		return "未知类型.Lib" + std::to_string(libId) + "." + std::to_string(typeId);
	}
	return "未知类型." + std::to_string(item.dataType);
}

std::string ResolveFormElementXmlName(const FormInfo::ElementInfo& item, SymbolResolver& resolver)
{
	std::string name = TrimAsciiCopy(resolver.ResolveType(item.dataType));
	if (!IsLikelyXmlElementName(name)) {
		name = BuildFallbackFormElementXmlName(item);
	}
	return name;
}

const FormInfo::ElementInfo* FindFormSelfElement(const FormInfo& form)
{
	for (const auto& item : form.elements) {
		if (!item.isMenu && epl_system_id::GetType(item.id) == epl_system_id::kTypeFormSelf) {
			return &item;
		}
	}
	for (const auto& item : form.elements) {
		if (!item.isMenu && item.dataType == 65537 && item.parent == 0) {
			return &item;
		}
	}
	for (const auto& item : form.elements) {
		if (!item.isMenu && item.dataType == 65537) {
			return &item;
		}
	}
	for (const auto& item : form.elements) {
		if (!item.isMenu) {
			return &item;
		}
	}
	return nullptr;
}

void AppendXmlLine(FormXml& formXml, int indent, const std::string& text)
{
	formXml.lines.push_back(std::string(static_cast<size_t>(indent) * 2, ' ') + text);
}

std::string BuildXmlOpenTag(
	const std::string& tagName,
	const std::vector<std::pair<std::string, std::string>>& attributes,
	bool selfClosing)
{
	std::ostringstream stream;
	stream << "<" << tagName;
	for (const auto& [key, value] : attributes) {
		stream << " " << key << "=\"" << EscapeXmlAttribute(value) << "\"";
	}
	stream << (selfClosing ? " />" : ">");
	return stream.str();
}

std::vector<std::pair<std::string, std::string>> BuildFormControlXmlAttributes(
	const FormInfo::ElementInfo& item,
	bool includeIdentity)
{
	std::vector<std::pair<std::string, std::string>> attributes;
	if (includeIdentity) {
		attributes.emplace_back("名称", TrimAsciiCopy(item.name));
		if (!TrimAsciiCopy(item.comment).empty()) {
			attributes.emplace_back("备注", TrimAsciiCopy(item.comment));
		}
	}

	attributes.emplace_back("左边", std::to_string(item.left));
	attributes.emplace_back("顶边", std::to_string(item.top));
	attributes.emplace_back("宽度", std::to_string(item.width));
	attributes.emplace_back("高度", std::to_string(item.height));
	if (!TrimAsciiCopy(item.tag).empty()) {
		attributes.emplace_back("标记", item.tag);
	}
	if (item.disable) {
		attributes.emplace_back("禁止", BoolToEText(true));
	}
	if (!item.visible) {
		attributes.emplace_back("可视", BoolToEText(false));
	}
	attributes.emplace_back("鼠标指针", EncodeBase64(item.cursor));
	attributes.emplace_back("可停留焦点", BoolToEText(item.tabStop));
	if (item.tabIndex != 0) {
		attributes.emplace_back("停留顺序", std::to_string(item.tabIndex));
	}
	if (item.locked) {
		attributes.emplace_back("锁定", BoolToEText(true));
	}
	// 第三方控件从空数据创建可能含未初始化状态，单次逆向重建相等不能证明稳定。
	// 保留原始持久化基底；回包仍按 XML 修改属性并校验，不复用任何可执行代码。
	attributes.emplace_back("扩展属性数据", EncodeBase64(item.extensionData));
	return attributes;
}

std::vector<std::pair<std::string, std::string>> BuildFormMenuXmlAttributes(const FormInfo::ElementInfo& item)
{
	std::vector<std::pair<std::string, std::string>> attributes;
	attributes.emplace_back("名称", TrimAsciiCopy(item.name));
	attributes.emplace_back("标题", item.text);
	if (item.selected) {
		attributes.emplace_back("选中", BoolToEText(true));
	}
	if (item.disable) {
		attributes.emplace_back("禁止", BoolToEText(true));
	}
	if (!item.visible) {
		attributes.emplace_back("可视", BoolToEText(false));
	}
	if (item.hotKey != 0) {
		attributes.emplace_back("快捷键", std::to_string(item.hotKey));
	}
	return attributes;
}

void AppendFormControlPropertyXmlAttributes(
	std::vector<std::pair<std::string, std::string>>& attributes,
	FormControlPropertyCodec& codec,
	const FormInfo::ElementInfo& item,
	const std::uint32_t formId,
	FormControlPropertySemanticData* outSemantic)
{
	if (outSemantic != nullptr) {
		*outSemantic = {};
	}
	std::vector<FormControlPropertyValue> values;
	std::string error;
	if (!codec.Decode(
			item.dataType,
			item.extensionData,
			formId,
			static_cast<std::uint32_t>(item.id),
			values,
			&error,
			outSemantic)) {
		AddRuntimeWarning("control_property_decode_failed: form=" + std::to_string(formId) +
			", unit=" + std::to_string(item.id) + ", type=" + std::to_string(item.dataType) + ", detail=" + error);
		return;
	}
	// lib2.h 的只读/不可初始化属性描述运行期状态，不是设计期持久化输入。
	// 例如浏览器的程序路径会随工作进程改变，导出后再次赋值会误报修改。
	const auto designWritable = [](const FormControlPropertyDefinition& definition) {
		return (definition.state & (UW_ONLY_READ | UW_CANNOT_INIT)) == 0;
	};
	if (outSemantic != nullptr) {
		std::erase_if(outSemantic->collections, [&](const auto& collection) {
			return !designWritable(collection.definition);
		});
		std::erase_if(outSemantic->structured, [&](const auto& node) {
			return std::any_of(values.begin(), values.end(), [&](const auto& value) {
				return value.definition.xmlName == node.name && !designWritable(value.definition);
			});
		});
	}
	for (const auto& value : values) {
		if (value.definition.xmlName.empty() || !designWritable(value.definition)) {
			continue;
		}
		attributes.emplace_back(
			value.definition.xmlName,
			FormControlPropertyCodec::ValueToXmlText(value));
	}
}

// 把解码出的结构化属性和集合整理成窗口 XML 子节点；写出 XML 与重建检查共用这一份节点。
std::vector<FormControlPropertyXmlNode> BuildFormControlPropertyXmlNodes(
	const std::string& tagName,
	const FormControlPropertySemanticData& semantic,
	const bool tabControl)
{
	std::vector<FormControlPropertyXmlNode> nodes;
	for (const auto& node : semantic.structured) {
		FormControlPropertyXmlNode property = node;
		property.name = tagName + "." + node.name;
		nodes.push_back(std::move(property));
	}
	for (const auto& collection : semantic.collections) {
		const std::string propertyName = !collection.definition.xmlName.empty()
			? collection.definition.xmlName : collection.definition.name;
		if (propertyName.empty()) continue;
		FormControlPropertyXmlNode container;
		container.name = tagName + "." + propertyName;
		if (collection.kind == FormControlPropertyCollectionKind::Integer) {
			for (std::size_t index = 0; index < collection.integerValues.size(); ++index) {
				container.children.push_back({ "项目", {{ "索引", std::to_string(index) },
					{ "数值", std::to_string(collection.integerValues[index]) }}, {} });
			}
		}
		else {
			const char* itemName = tabControl ? "子夹" : "项目";
			const char* valueName = tabControl ? "标题" : "文本";
			for (std::size_t index = 0; index < collection.textValues.size(); ++index) {
				container.children.push_back({ itemName, {{ "索引", std::to_string(index) },
					{ valueName, collection.textValues[index] }}, {} });
			}
		}
		nodes.push_back(std::move(container));
	}
	return nodes;
}

void AppendFormControlPropertyXmlNode(
	FormXml& formXml,
	const int indent,
	const FormControlPropertyXmlNode& node)
{
	// 带属性的叶子节点自闭合；集合容器即使为空也保留成对标签，便于直接添加项目。
	if (node.children.empty() && !node.attributes.empty()) {
		AppendXmlLine(formXml, indent, BuildXmlOpenTag(node.name, node.attributes, true));
		return;
	}
	AppendXmlLine(formXml, indent, BuildXmlOpenTag(node.name, node.attributes, false));
	for (const auto& child : node.children) {
		AppendFormControlPropertyXmlNode(formXml, indent + 1, child);
	}
	AppendXmlLine(formXml, indent, "</" + node.name + ">");
}

std::vector<FormControlSupportLibrary> BuildFormControlSupportLibraries(const ProgramSection& program)
{
	std::vector<FormControlSupportLibrary> libraries;
	libraries.reserve(program.header.supportLibraryInfo.size());
	for (const auto& rawInfo : program.header.supportLibraryInfo) {
		FormControlSupportLibrary library;
		library.fileName = GetFirstSupportLibraryToken(rawInfo);
		libraries.push_back(std::move(library));
	}
	return libraries;
}

std::string BuildQualifiedMethodName(SymbolResolver& resolver, const std::int32_t methodId)
{
	if (methodId == 0) {
		return std::string();
	}

	std::string ownerName;
	const std::string methodName = TrimAsciiCopy(resolver.ResolveUserName(methodId));
	if (resolver.TryGetMethodOwnerName(methodId, ownerName) && !TrimAsciiCopy(ownerName).empty()) {
		return TrimAsciiCopy(ownerName) + "::" + methodName;
	}
	return methodName;
}

void AppendFormControlEventXmlLines(
	FormXml& formXml,
	const FormInfo::ElementInfo& item,
	const std::string& tagName,
	const int indent,
	SymbolResolver& resolver)
{
	for (const auto& [eventKey, handlerId] : item.events) {
		std::vector<std::pair<std::string, std::string>> attributes;
		attributes.emplace_back("索引", std::to_string(eventKey));
		attributes.emplace_back("名称", resolver.ResolveLibTypeEventName(item.dataType, eventKey));
		const std::string handlerName = BuildQualifiedMethodName(resolver, handlerId);
		if (!handlerName.empty()) {
			attributes.emplace_back("处理器", handlerName);
		}
		AppendXmlLine(formXml, indent, BuildXmlOpenTag(tagName + ".事件", attributes, true));
	}
}

void AppendFormMenuEventXmlLines(
	FormXml& formXml,
	const FormInfo::ElementInfo& item,
	const int indent,
	SymbolResolver& resolver)
{
	if (item.clickEvent == 0) {
		return;
	}

	std::vector<std::pair<std::string, std::string>> attributes;
	attributes.emplace_back("名称", "单击");
	const std::string handlerName = BuildQualifiedMethodName(resolver, item.clickEvent);
	if (!handlerName.empty()) {
		attributes.emplace_back("处理器", handlerName);
	}
	AppendXmlLine(formXml, indent, BuildXmlOpenTag("菜单.事件", attributes, true));
}

void BuildFormXmlEntries(
	const ModuleSections& sections,
	const GenerateOptions& options,
	Document& outDocument,
	SymbolResolver& resolver)
{
	if (sections.resources.forms.empty()) {
		return;
	}

	FormControlPropertyCodec propertyCodec(
		outDocument.sourcePath,
		BuildFormControlSupportLibraries(sections.program),
		options.supportLibrarySearchDirectories,
		options.restrictSupportLibrarySearch);
	for (const auto& form : sections.resources.forms) {
		FormXml formXml;
		// 匿名窗口的 XML 声明、文件名、绑定和代码引用使用同一符号名。
		formXml.name = TrimAsciiCopy(resolver.ResolveUserName(form.header.dwId));
		formXml.lines.push_back("<?xml version=\"1.0\" encoding=\"UTF-8\"?>");

		const FormInfo::ElementInfo* formSelf = FindFormSelfElement(form);
		FormControlPropertySemanticData rootSemantic;
		auto rootAttributes = formSelf != nullptr
			? BuildFormControlXmlAttributes(*formSelf, false)
			: std::vector<std::pair<std::string, std::string>>();
		std::vector<FormControlPropertyXmlNode> rootPropertyNodes;
		if (formSelf != nullptr) {
			AppendFormControlPropertyXmlAttributes(
				rootAttributes,
				propertyCodec,
				*formSelf,
				static_cast<std::uint32_t>(form.header.dwId),
				&rootSemantic);
			rootPropertyNodes = BuildFormControlPropertyXmlNodes("窗口", rootSemantic, false);
		}
		rootAttributes.insert(rootAttributes.begin(), std::make_pair("名称", formXml.name));
		if (!TrimAsciiCopy(form.comment).empty()) {
			rootAttributes.insert(rootAttributes.begin() + 1, std::make_pair("备注", TrimAsciiCopy(form.comment)));
		}
		AppendXmlLine(formXml, 0, BuildXmlOpenTag("窗口", rootAttributes, false));
		for (const auto& node : rootPropertyNodes) {
			AppendFormControlPropertyXmlNode(formXml, 1, node);
		}
		std::set<std::int32_t> listedEventTypes;
		for (const auto& element : form.elements) {
			if (!element.isMenu) listedEventTypes.insert(element.dataType);
		}
		for (const auto dataType : listedEventTypes) {
			std::vector<FormControlEventDefinition> events;
			if (!propertyCodec.ReadEvents(dataType, events, nullptr) || events.empty()) continue;
			AppendXmlLine(formXml, 1, BuildXmlOpenTag("窗口.事件定义", {{"控件类型", resolver.ResolveType(dataType)}}, false));
			for (const auto& event : events) {
				AppendXmlLine(formXml, 2, BuildXmlOpenTag("事件", {{"名称", event.name}, {"索引", std::to_string(event.index)},
					{"返回类型", event.returnType == 0 ? "" : resolver.ResolveType(event.returnType)}}, false));
				for (const auto& parameter : event.parameters) {
					AppendXmlLine(formXml, 3, BuildXmlOpenTag("参数", {{"名称", parameter.name},
						{"类型", resolver.ResolveType(parameter.type)}, {"参考", BoolToEText(parameter.byReference)}}, true));
				}
				AppendXmlLine(formXml, 2, "</事件>");
			}
			AppendXmlLine(formXml, 1, "</窗口.事件定义>");
		}
		if (formSelf != nullptr) {
			AppendFormControlEventXmlLines(formXml, *formSelf, "窗口", 1, resolver);
		}

		struct MenuNode {
			const FormInfo::ElementInfo* item = nullptr;
			std::vector<size_t> children;
		};

		std::vector<MenuNode> menuNodes;
		std::vector<size_t> menuRoots;
		std::vector<size_t> menuStack;
		for (const auto& item : form.elements) {
			if (!item.isMenu) {
				continue;
			}
			while (menuStack.size() > static_cast<size_t>((std::max)(item.level, 0))) {
				menuStack.pop_back();
			}
			const size_t newIndex = menuNodes.size();
			menuNodes.push_back(MenuNode{ &item, {} });
			if (menuStack.empty()) {
				menuRoots.push_back(newIndex);
			}
			else {
				menuNodes[menuStack.back()].children.push_back(newIndex);
			}
			menuStack.push_back(newIndex);
		}

		if (!menuRoots.empty()) {
			AppendXmlLine(formXml, 1, "<窗口.菜单>");
			std::function<void(size_t, int)> renderMenu = [&](size_t nodeIndex, int indent) {
				const MenuNode& node = menuNodes[nodeIndex];
				auto attributes = BuildFormMenuXmlAttributes(*node.item);
				// 匿名菜单的声明名称必须与代码引用使用同一原生符号。
				attributes.front().second = resolver.ResolveUserName(node.item->id | epl_system_id::kTypeFormMenu);
				const bool hasEventBinding = node.item->clickEvent != 0;
				if (node.children.empty() && !hasEventBinding) {
					AppendXmlLine(formXml, indent, BuildXmlOpenTag("菜单", attributes, true));
					return;
				}

				AppendXmlLine(formXml, indent, BuildXmlOpenTag("菜单", attributes, false));
				AppendFormMenuEventXmlLines(formXml, *node.item, indent + 1, resolver);
				for (const size_t childIndex : node.children) {
					renderMenu(childIndex, indent + 1);
				}
				AppendXmlLine(formXml, indent, "</菜单>");
			};

			for (const size_t nodeIndex : menuRoots) {
				renderMenu(nodeIndex, 2);
			}
			AppendXmlLine(formXml, 1, "</窗口.菜单>");
		}

		std::vector<const FormInfo::ElementInfo*> controls;
		controls.reserve(form.elements.size());
		for (const auto& item : form.elements) {
			if (item.isMenu) {
				continue;
			}
			if (formSelf != nullptr && &item == formSelf) {
				continue;
			}
			controls.push_back(&item);
		}

		std::unordered_map<std::int32_t, const FormInfo::ElementInfo*> controlById;
		controlById.reserve(controls.size());
		for (const auto* item : controls) {
			controlById[item->id] = item;
		}

		const auto findControlById = [&](std::int32_t childId) -> const FormInfo::ElementInfo* {
			if (const auto it = controlById.find(childId); it != controlById.end()) {
				return it->second;
			}

			for (const auto* item : controls) {
				if ((item->id & epl_system_id::kMaskNum) == (childId & epl_system_id::kMaskNum)) {
					return item;
				}
			}
			return nullptr;
		};

		std::vector<const FormInfo::ElementInfo*> rootControls;
		for (const auto* item : controls) {
			if (item->parent == 0) {
				rootControls.push_back(item);
			}
		}

		std::function<void(const FormInfo::ElementInfo&, int)> renderControl = [&](const FormInfo::ElementInfo& item, int indent) {
			const std::string tagName = ResolveFormElementXmlName(item, resolver);
			FormControlPropertySemanticData semantic;
			auto attributes = BuildFormControlXmlAttributes(item, true);
			attributes.front().second = resolver.ResolveUserName(item.id | epl_system_id::kTypeFormControl);
			AppendFormControlPropertyXmlAttributes(
				attributes,
				propertyCodec,
				item,
				static_cast<std::uint32_t>(form.header.dwId),
				&semantic);
			const bool isTabControl = resolver.IsTabControlDataType(item.dataType);
			const auto propertyNodes = BuildFormControlPropertyXmlNodes(tagName, semantic, isTabControl);
			const bool hasChildren = !item.children.empty();
			const bool hasEventBindings = !item.events.empty();
			if (!hasChildren && !hasEventBindings && propertyNodes.empty()) {
				AppendXmlLine(formXml, indent, BuildXmlOpenTag(tagName, attributes, true));
				return;
			}

			AppendXmlLine(formXml, indent, BuildXmlOpenTag(tagName, attributes, false));
			for (const auto& node : propertyNodes) {
				AppendFormControlPropertyXmlNode(formXml, indent + 1, node);
			}
			AppendFormControlEventXmlLines(formXml, item, tagName, indent + 1, resolver);
			if (isTabControl) {
				std::vector<const FormInfo::ElementInfo*> currentGroup;
				auto flushTabGroup = [&]() {
					AppendXmlLine(formXml, indent + 1, "<" + tagName + ".子夹>");
					for (const auto* child : currentGroup) {
						renderControl(*child, indent + 2);
					}
					AppendXmlLine(formXml, indent + 1, "</" + tagName + ".子夹>");
					currentGroup.clear();
				};

				for (const std::int32_t childId : item.children) {
					if (childId == 0) {
						flushTabGroup();
						continue;
					}
					if (const auto* child = findControlById(childId); child != nullptr) {
						currentGroup.push_back(child);
					}
				}
				flushTabGroup();
			}
			else {
				for (const std::int32_t childId : item.children) {
					if (childId == 0) {
						continue;
					}
					if (const auto* child = findControlById(childId); child != nullptr) {
						renderControl(*child, indent + 1);
					}
				}
			}
			AppendXmlLine(formXml, indent, "</" + tagName + ">");
		};

		for (const auto* item : rootControls) {
			renderControl(*item, 1);
		}

		AppendXmlLine(formXml, 0, "</窗口>");
		outDocument.formXmls.push_back(std::move(formXml));
	}
}

void BuildFormPage(const ModuleSections& sections, Document& outDocument)
{
	if (sections.resources.forms.empty()) {
		return;
	}
	Page page;
	page.typeName = "窗口/表单";
	page.name = "窗口";
	AppendLine(page, ".版本 2");
	AppendLine(page, "");
	for (const auto& item : sections.resources.forms) {
		AppendLine(page, BuildDefinitionLine("窗口", { TrimAsciiCopy(item.name), TrimAsciiCopy(item.comment) }));
	}
	outDocument.pages.push_back(std::move(page));
}

bool BuildDocumentWithResolver(
	const ModuleSections& sections,
	const std::string& sourcePath,
	const GenerateOptions& options,
	Document& outDocument,
	const AnonymousTypeHints& anonymousTypeHints,
	SymbolResolver& resolver)
{
	runtime_logger::OperationStageTimer timer("build_document", sourcePath);
	Document document;
	document.sourcePath = sourcePath;
	document.projectName = sections.hasUserInfo && !TrimAsciiCopy(sections.userInfo.programName).empty()
		? TrimAsciiCopy(sections.userInfo.programName)
		: (sourcePath.empty() ? std::string("memory_serialize_project") : Utf8PathToPath(sourcePath).stem().string());
	document.versionText = BuildVersionText(sections);

	BuildDependencies(sections, document);
	timer.Record("dependencies");
	BuildProgramPages(sections, anonymousTypeHints, options, document, resolver);
	resolver.SetCurrentFunction(nullptr);
	timer.Record("source_pages");
	BuildGlobalPage(sections, anonymousTypeHints, options, document, resolver);
	BuildStructPage(sections, anonymousTypeHints, options, document, resolver);
	BuildDllPage(sections, anonymousTypeHints, options, document, resolver);
	BuildFormPage(sections, document);
	timer.Record("declarations");
	BuildFormXmlEntries(sections, options, document, resolver);
	timer.Record("form_properties");
	BuildConstantPage(sections, options, document, resolver);
	timer.Record("constants");
	outDocument = std::move(document);
	return true;
}

bool BuildDocumentFromSections(
	const ModuleSections& sections,
	const std::string& sourcePath,
	const GenerateOptions& options,
	Document& outDocument)
{
	const auto hints = BuildAnonymousTypeHints(sections, sourcePath);
	SymbolResolver resolver(sections.program, sections.resources, sourcePath,
		&sections.losable.removedDefinedItems, &options.supportLibrarySearchDirectories,
		options.restrictSupportLibrarySearch);
	return BuildDocumentWithResolver(sections, sourcePath, options, outDocument, hints, resolver);
}

std::string JoinPageLines(const std::vector<std::string>& lines)
{
	std::ostringstream stream;
	for (size_t index = 0; index < lines.size(); ++index) {
		if (index != 0) {
			stream << "\r\n";
		}
		stream << lines[index];
	}
	return stream.str();
}

std::string BuildProgramPageBaseClassName(const CodePageInfo& pageInfo, SymbolResolver& resolver)
{
	std::string baseClassName;
	if (pageInfo.baseClass != 0 && pageInfo.baseClass != -1) {
		baseClassName = TrimAsciiCopy(resolver.ResolveType(pageInfo.baseClass));
	}
	if (baseClassName == "窗口" || baseClassName == "对象" || baseClassName == "<对象>") {
		baseClassName.clear();
	}
	return baseClassName;
}

bool IsHeaderClassPage(const CodePageInfo& pageInfo)
{
	return pageInfo.baseClass != 0;
}

std::string BuildPublicHeaderText(
	const ModuleSections& sections,
	const std::string& sourcePath,
	const std::vector<EComDependencyRecord>& dependencyRecords,
	const AnonymousTypeHints& anonymousTypeHints,
	const GenerateOptions& options,
	SymbolResolver& resolver)
{
	if (DetectSourceFileKindFromPath(sourcePath) != SourceFileKind::EC) {
		return std::string();
	}

	const std::string projectName = sections.hasUserInfo && !TrimAsciiCopy(sections.userInfo.programName).empty()
		? TrimAsciiCopy(sections.userInfo.programName)
		: (sourcePath.empty() ? std::string("memory_serialize_project") : Utf8PathToPath(sourcePath).stem().string());
	const std::string author = sections.hasUserInfo ? TrimAsciiCopy(sections.userInfo.author) : std::string();
	const std::vector<std::string> commentLines = NormalizeModuleCommentLines(
		sections.hasUserInfo ? sections.userInfo.programComment : std::string(),
		projectName);

	std::vector<std::string> lines;
	lines.push_back("模块名称：" + projectName);
	lines.push_back("作者：" + author);
	lines.push_back("版本：" + BuildVersionText(sections));
	lines.push_back("");
	lines.push_back(projectName);
	lines.push_back("@备注:");
	lines.insert(lines.end(), commentLines.begin(), commentLines.end());
	lines.push_back("");
	lines.push_back("------------------------------");
	lines.push_back("");
	lines.push_back(".版本 2");

	const auto appendBlankLine = [&lines]() {
		if (!lines.empty() && lines.back() != "") {
			lines.push_back("");
		}
	};
	const auto appendPublicMethod = [&lines, &resolver](const FunctionInfo& functionInfo) {
		lines.push_back(BuildDefinitionLine(
			"子程序",
			{
				TrimAsciiCopy(resolver.ResolveUserName(functionInfo.header.dwId)),
				TrimAsciiCopy(resolver.ResolveType(functionInfo.returnType)),
				"公开",
				TrimAsciiCopy(functionInfo.comment),
			}));
		for (const auto& param : functionInfo.params) {
			lines.push_back(BuildMethodParameterLine(param, resolver));
		}
	};

	bool hasBodyContent = false;
	GenerateOptions publicHeaderOptions;
	publicHeaderOptions.includeImportedPages = true;
	// 公开类的继承链也是模块接口的一部分，保留非公开基类及其公开成员。
	std::unordered_set<std::int32_t> headerClasses;
	for (const auto& page : sections.program.codePages) {
		if (!IsHeaderClassPage(page) || !IsProgramPagePublic(sections, page.header.dwId)) continue;
		const CodePageInfo* current = &page;
		while (current != nullptr && headerClasses.insert(current->header.dwId).second) {
			const auto found = std::find_if(sections.program.codePages.begin(), sections.program.codePages.end(),
				[&](const CodePageInfo& candidate) { return candidate.header.dwId == current->baseClass; });
			current = found == sections.program.codePages.end() ? nullptr : &*found;
		}
	}
	// 公开接口引用的私有结构仍是 ABI 的一部分，递归补齐其成员类型。
	std::unordered_set<std::int32_t> headerStructs;
	const auto requireStruct = [&](const std::int32_t id) {
		if (std::any_of(sections.program.dataTypes.begin(), sections.program.dataTypes.end(),
			[&](const auto& item) { return item.header.dwId == id; })) headerStructs.insert(id);
	};
	for (const auto& item : sections.program.dataTypes)
		if (IsStructPublic(item) && !IsStructHidden(item)) requireStruct(item.header.dwId);
	for (const auto& item : sections.program.globals)
		if ((item.attr & 0x0100) != 0) requireStruct(item.dataType);
	for (const auto& item : sections.program.functions) {
		if ((item.attr & 0x8) == 0) continue;
		requireStruct(item.returnType);
		for (const auto& param : item.params) requireStruct(param.dataType);
	}
	for (const auto& item : sections.program.dlls) {
		if ((item.attr & 0x2) == 0) continue;
		requireStruct(item.returnType);
		for (const auto& param : item.params) requireStruct(param.dataType);
	}
	for (size_t previous = 0; previous != headerStructs.size();) {
		previous = headerStructs.size();
		for (const auto& item : sections.program.dataTypes)
			if (headerStructs.contains(item.header.dwId))
				for (const auto& member : item.members) requireStruct(member.dataType);
	}
	const auto appendProgramPages = [&](const bool classPagesOnly) {
		for (const auto& pageInfo : sections.program.codePages) {
			const auto functions = resolver.CollectPageFunctions(pageInfo);
			if (!headerClasses.contains(pageInfo.header.dwId) &&
				!ShouldKeepPage(sections, dependencyRecords, pageInfo, functions, publicHeaderOptions)) {
				continue;
			}

			const bool isClassPage = IsHeaderClassPage(pageInfo);
			if (isClassPage != classPagesOnly) {
				continue;
			}
			if (isClassPage && !headerClasses.contains(pageInfo.header.dwId)) {
				continue;
			}

			std::vector<const FunctionInfo*> publicFunctions;
			for (const auto* functionInfo : functions) {
				if (functionInfo == nullptr || (!isClassPage && IsImportedFunction(*functionInfo)) || (functionInfo->attr & 0x8) == 0) {
					continue;
				}
				publicFunctions.push_back(functionInfo);
			}
			if (!isClassPage && publicFunctions.empty()) {
				continue;
			}

			appendBlankLine();
			hasBodyContent = true;
			if (isClassPage) {
				lines.push_back(BuildDefinitionLine(
					"程序集",
					{
						TrimAsciiCopy(resolver.ResolveUserName(pageInfo.header.dwId)),
						BuildProgramPageBaseClassName(pageInfo, resolver),
						IsProgramPagePublic(sections, pageInfo.header.dwId) ? "公开" : std::string(),
						pageInfo.comment,
					}));
			}
			for (const auto* functionInfo : publicFunctions) {
				if (isClassPage) {
					lines.push_back("");
				}
				appendPublicMethod(*functionInfo);
			}
		}
	};
	appendProgramPages(false);

	for (const auto& item : sections.program.globals) {
		if ((item.attr & 0x0100) == 0 || IsGlobalHidden(item) || IsDependencyDefinedId(dependencyRecords, item.marker)) {
			continue;
		}
		appendBlankLine();
		hasBodyContent = true;
		lines.push_back(BuildGlobalVariableLine(item, resolver));
	}

	for (const auto& item : sections.program.dataTypes) {
		if (IsTxt2EPlaceholderStruct(item) ||
			!headerStructs.contains(item.header.dwId) ||
			IsDependencyDefinedId(dependencyRecords, item.header.dwId)) {
			continue;
		}
		appendBlankLine();
		hasBodyContent = true;
		std::string typeName = TrimAsciiCopy(item.name);
		if (typeName.empty()) {
			if (const auto it = anonymousTypeHints.localTypeAliases.find(item.header.dwId); it != anonymousTypeHints.localTypeAliases.end()) {
				typeName = it->second;
			}
			else {
				typeName = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
			}
		}
		lines.push_back(BuildDefinitionLine(
			"数据类型",
			{
				typeName,
				"公开",
				item.comment,
			}));
		for (const auto& member : item.members) {
			lines.push_back(BuildStructMemberLine(
				member,
				ResolveMemberTypeWithHints(member, typeName, resolver, anonymousTypeHints),
				resolver));
		}
	}

	appendProgramPages(true);

	for (const auto& item : sections.program.dlls) {
		if ((item.attr & 0x2) == 0 || IsDllHidden(item) || IsDependencyDefinedId(dependencyRecords, item.header.dwId)) {
			continue;
		}
		appendBlankLine();
		hasBodyContent = true;
		const std::string dllName = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
		lines.push_back(BuildDefinitionLine(
			"DLL命令",
			{
				dllName,
				TrimAsciiCopy(resolver.ResolveType(item.returnType)),
				QuoteIfNotEmpty(item.fileName),
				QuoteIfNotEmpty(item.commandName),
				"公开",
				item.comment,
			}));
		for (const auto& param : item.params) {
			lines.push_back(BuildDllParameterLine(
				param,
				ResolveDllParamTypeWithHints(param, dllName, resolver, anonymousTypeHints),
				resolver));
		}
	}

	for (const auto& item : sections.resources.constants) {
		if (item.pageType != kConstPageValue ||
			item.valueText == "<图片>" ||
			item.valueText == "<声音>" ||
			(item.attr & 0x2) == 0 ||
			IsConstantHidden(item) ||
			IsDependencyDefinedId(dependencyRecords, item.marker)) {
			continue;
		}

		std::string valueText = item.valueText;
		if (StartsWithText(valueText, kTextLiteralLeftQuote) && EndsWithText(valueText, kTextLiteralRightQuote)) {
			valueText = BuildDumpTextLiteral(
				StripWrappedText(valueText, kTextLiteralLeftQuote, kTextLiteralRightQuote),
				item.longText);
		}
		else if (!valueText.empty() &&
			valueText.find_first_of("eE") != std::string::npos &&
			valueText.find_first_not_of("0123456789+-.eE") == std::string::npos) {
			try {
				valueText = FormatNumberLiteral(std::stod(valueText));
			}
			catch (...) {
			}
		}

		appendBlankLine();
		hasBodyContent = true;
		lines.push_back(BuildDefinitionLine(
			"常量",
			{
				TrimAsciiCopy(resolver.ResolveUserName(item.marker)),
				Quote(valueText),
				"公开",
				item.comment,
			}));
	}

	while (!lines.empty() && lines.back().empty() && !hasBodyContent) {
		lines.pop_back();
	}
	while (!lines.empty() && lines.back().empty()) {
		lines.pop_back();
	}
	return JoinPageLines(lines);
}

struct SnapshotVariableDef {
	std::string name;
	std::string typeName;
	std::string flagsText;
	std::string arrayText;
	std::string comment;
};

struct SnapshotMethodDef {
	std::string name;
	std::string returnTypeName;
	bool isPublic = false;
	std::string comment;
	std::vector<SnapshotVariableDef> params;
	std::vector<SnapshotVariableDef> locals;
	std::vector<std::string> bodyLines;
};

struct SnapshotClassDef {
	std::string name;
	std::string baseClassName;
	bool hasBaseClassField = false;
	bool isPublic = false;
	std::string comment;
	std::vector<SnapshotVariableDef> vars;
	std::vector<SnapshotMethodDef> methods;
};

std::vector<std::string> SplitTopLevelCommaFieldsForSnapshot(const std::string& text)
{
	std::vector<std::string> fields;
	std::string current;
	bool inQuote = false;
	for (const char ch : text) {
		if (ch == '"') {
			inQuote = !inQuote;
			current.push_back(ch);
			continue;
		}
		if (ch == ',' && !inQuote) {
			fields.push_back(TrimAsciiCopy(current));
			current.clear();
			continue;
		}
		current.push_back(ch);
	}
	fields.push_back(TrimAsciiCopy(current));
	return fields;
}

bool ParseDefinitionFieldsForSnapshot(
	const std::string& line,
	const std::string& keyword,
	std::vector<std::string>& outFields)
{
	const std::string prefix = "." + keyword;
	if (!StartsWith(line, prefix)) {
		return false;
	}
	const std::string rest = TrimAsciiCopy(line.substr(prefix.size()));
	if (rest.empty()) {
		outFields.clear();
		return true;
	}
	outFields = SplitTopLevelCommaFieldsForSnapshot(rest);
	return true;
}

std::string GetSnapshotFieldOrEmpty(const std::vector<std::string>& fields, const size_t index)
{
	return index < fields.size() ? fields[index] : std::string();
}

std::string JoinSnapshotFields(const std::vector<std::string>& fields)
{
	std::ostringstream stream;
	for (size_t index = 0; index < fields.size(); ++index) {
		if (index != 0) {
			stream << "\n";
		}
		stream << fields[index];
	}
	return stream.str();
}

std::string ComputeSnapshotVariableDigest(const SnapshotVariableDef& variable)
{
	std::ostringstream stream;
	stream << "name=" << variable.name << "\n";
	stream << "type=" << variable.typeName << "\n";
	stream << "flags=" << variable.flagsText << "\n";
	stream << "array=" << variable.arrayText << "\n";
	stream << "comment=" << variable.comment;
	return ComputeTextDigest(stream.str());
}

std::string ComputeGlobalSnapshotDigest(const VariableInfo& info, SymbolResolver& resolver)
{
	SnapshotVariableDef snapshot;
	snapshot.name = TrimAsciiCopy(resolver.ResolveDeclarationName(info.name, info.comment, info.marker));
	snapshot.typeName = BuildTypeField(info, resolver);
	snapshot.flagsText = (info.attr & 0x0100) != 0 ? "公开" : std::string();
	snapshot.arrayText = BuildArraySuffix(info.arrayBounds);
	snapshot.comment = TrimAsciiCopy(info.comment);
	return ComputeSnapshotVariableDigest(snapshot);
}

std::string ComputeDllParamSnapshotDigest(
	const VariableInfo& info,
	const std::string& resolvedType,
	SymbolResolver& resolver)
{
	SnapshotVariableDef snapshot;
	snapshot.name = TrimAsciiCopy(resolver.ResolveDeclarationName(info.name, info.comment, info.marker));
	snapshot.typeName = resolvedType;
	std::vector<std::string> flags;
	if ((info.attr & kVarAttrByRef) != 0) {
		flags.push_back("传址");
	}
	if ((info.attr & kVarAttrArray) != 0) {
		flags.push_back("数组");
	}
	snapshot.flagsText = JoinStrings(flags, " ");
	snapshot.comment = TrimAsciiCopy(info.comment);
	return ComputeSnapshotVariableDigest(snapshot);
}

std::string ComputeStructMemberSnapshotDigest(
	const VariableInfo& info,
	const std::string& resolvedType,
	SymbolResolver& resolver)
{
	SnapshotVariableDef snapshot;
	snapshot.name = TrimAsciiCopy(resolver.ResolveDeclarationName(info.name, info.comment, info.marker));
	snapshot.typeName = resolvedType;
	snapshot.flagsText = (info.attr & kVarAttrByRef) != 0 ? "传址" : std::string();
	snapshot.arrayText = BuildArraySuffix(info.arrayBounds);
	snapshot.comment = TrimAsciiCopy(info.comment);
	return ComputeSnapshotVariableDigest(snapshot);
}

std::string ComputeStructSnapshotDigest(
	const DataTypeInfo& item,
	SymbolResolver& resolver,
	const AnonymousTypeHints& hints)
{
	std::ostringstream stream;
	// 身份摘要必须使用导出声明名，与同名类消歧后的文本保持一致。
	std::string typeName = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
	if (typeName.empty()) {
		if (const auto it = hints.localTypeAliases.find(item.header.dwId); it != hints.localTypeAliases.end()) {
			typeName = it->second;
		}
		else {
			typeName = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
		}
	}
	stream << "name=" << typeName << "\n";
	stream << "public=" << (IsStructPublic(item) ? 1 : 0) << "\n";
	stream << "comment=" << TrimAsciiCopy(item.comment) << "\n";
	stream << "members=" << item.members.size() << "\n";
	for (const auto& member : item.members) {
		stream << ComputeStructMemberSnapshotDigest(
			member,
			ResolveMemberTypeWithHints(member, typeName, resolver, hints),
			resolver) << "\n";
	}
	return ComputeTextDigest(stream.str());
}

std::string BuildConstantSnapshotValueText(const ConstantInfo& item)
{
	std::string valueText = item.valueText;
	if (StartsWithText(valueText, kTextLiteralLeftQuote) && EndsWithText(valueText, kTextLiteralRightQuote)) {
		valueText = BuildDumpTextLiteral(
			StripWrappedText(valueText, kTextLiteralLeftQuote, kTextLiteralRightQuote),
			item.longText);
	}
	else if (!valueText.empty() &&
		valueText.find_first_of("eE") != std::string::npos &&
		valueText.find_first_not_of("0123456789+-.eE") == std::string::npos) {
		try {
			valueText = FormatNumberLiteral(std::stod(valueText));
		}
		catch (...) {
		}
	}
	return valueText;
}

std::string ComputeConstantSnapshotDigest(const ConstantInfo& item, SymbolResolver& resolver)
{
	std::ostringstream stream;
	stream << "name=" << TrimAsciiCopy(resolver.ResolveUserName(item.marker)) << "\n";
	stream << "value=" << BuildConstantSnapshotValueText(item) << "\n";
	stream << "longText=" << (item.longText ? 1 : 0) << "\n";
	stream << "public=" << ((item.attr & 0x0002) != 0 ? 1 : 0) << "\n";
	stream << "comment=" << TrimAsciiCopy(item.comment);
	return ComputeTextDigest(stream.str());
}

std::string ComputeResourceSnapshotDigest(const ConstantInfo& item, SymbolResolver& resolver)
{
	const std::string dataDigest = ComputeTextDigest(std::string(
		reinterpret_cast<const char*>(item.rawData.data()),
		item.rawData.size()));
	std::ostringstream stream;
	stream << "pageType=" << item.pageType << "\n";
	stream << "name=" << TrimAsciiCopy(resolver.ResolveUserName(item.marker)) << "\n";
	stream << "public=" << ((item.attr & 0x0002) != 0 ? 1 : 0) << "\n";
	stream << "comment=" << TrimAsciiCopy(item.comment) << "\n";
	stream << "data=" << dataDigest;
	return ComputeTextDigest(stream.str());
}

std::string ComputeDllSnapshotDigest(
	const DllInfo& item,
	SymbolResolver& resolver,
	const AnonymousTypeHints& hints)
{
	std::ostringstream stream;
	stream << "name=" << TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId)) << "\n";
	stream << "return=" << TrimAsciiCopy(resolver.ResolveType(item.returnType)) << "\n";
	stream << "file=" << item.fileName << "\n";
	stream << "command=" << item.commandName << "\n";
	stream << "public=" << ((item.attr & 0x2) != 0 ? 1 : 0) << "\n";
	stream << "comment=" << TrimAsciiCopy(item.comment) << "\n";
	stream << "params=" << item.params.size() << "\n";
	const std::string dllName = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
	for (const auto& param : item.params) {
		stream << ComputeDllParamSnapshotDigest(
			param,
			ResolveDllParamTypeWithHints(param, dllName, resolver, hints),
			resolver) << "\n";
	}
	return ComputeTextDigest(stream.str());
}

std::string ComputeSnapshotMethodDigest(const SnapshotMethodDef& method)
{
	std::ostringstream stream;
	stream << "name=" << method.name << "\n";
	stream << "return=" << method.returnTypeName << "\n";
	stream << "public=" << (method.isPublic ? 1 : 0) << "\n";
	stream << "comment=" << method.comment << "\n";
	stream << "params=" << method.params.size() << "\n";
	for (const auto& item : method.params) {
		stream << ComputeSnapshotVariableDigest(item) << "\n";
	}
	stream << "locals=" << method.locals.size() << "\n";
	for (const auto& item : method.locals) {
		stream << ComputeSnapshotVariableDigest(item) << "\n";
	}
	stream << "body=";
	for (size_t lineIndex = 0; lineIndex < method.bodyLines.size(); ++lineIndex) {
		if (lineIndex != 0) {
			stream << "\r\n";
		}
		stream << method.bodyLines[lineIndex];
	}
	return ComputeTextDigest(stream.str());
}

std::string ComputeSnapshotClassShapeDigest(const SnapshotClassDef& snapshot)
{
	std::ostringstream stream;
	stream << "name=" << snapshot.name << "\n";
	stream << "base=" << (snapshot.hasBaseClassField && snapshot.baseClassName.empty()
		? std::string("<对象>")
		: snapshot.baseClassName) << "\n";
	stream << "public=" << (snapshot.isPublic ? 1 : 0) << "\n";
	stream << "comment=" << snapshot.comment << "\n";
	stream << "vars=" << snapshot.vars.size() << "\n";
	for (const auto& item : snapshot.vars) {
		stream << ComputeSnapshotVariableDigest(item) << "\n";
	}
	return ComputeTextDigest(stream.str());
}

bool TryBuildProgramPageSnapshot(const Page& page, SnapshotClassDef& outSnapshot)
{
	outSnapshot = {};

	size_t index = 0;
	while (index < page.lines.size() && TrimAsciiCopy(page.lines[index]) != ".版本 2") {
		++index;
	}
	if (index < page.lines.size()) {
		++index;
	}
	while (index < page.lines.size()) {
		const std::string trimmed = TrimAsciiCopy(page.lines[index]);
		if (trimmed.empty() || StartsWith(trimmed, ".支持库 ")) {
			++index;
			continue;
		}
		break;
	}

	std::vector<std::string> fields;
	if (index >= page.lines.size() || !ParseDefinitionFieldsForSnapshot(TrimAsciiCopy(page.lines[index]), "程序集", fields)) {
		return false;
	}
	outSnapshot.name = GetSnapshotFieldOrEmpty(fields, 0);
	outSnapshot.baseClassName = GetSnapshotFieldOrEmpty(fields, 1);
	outSnapshot.hasBaseClassField = fields.size() == 2 || !outSnapshot.baseClassName.empty();
	outSnapshot.isPublic = GetSnapshotFieldOrEmpty(fields, 2) == "公开";
	if (fields.size() > 3) {
		std::vector<std::string> remain(fields.begin() + 3, fields.end());
		outSnapshot.comment = JoinSnapshotFields(remain);
	}
	++index;

	while (index < page.lines.size()) {
		const std::string trimmed = TrimAsciiCopy(page.lines[index]);
		if (trimmed.empty()) {
			++index;
			continue;
		}
		if (StartsWith(trimmed, ".程序集变量")) {
			if (!ParseDefinitionFieldsForSnapshot(trimmed, "程序集变量", fields)) {
				++index;
				continue;
			}
			SnapshotVariableDef variable;
			variable.name = GetSnapshotFieldOrEmpty(fields, 0);
			variable.typeName = GetSnapshotFieldOrEmpty(fields, 1);
			variable.arrayText = GetSnapshotFieldOrEmpty(fields, 3);
			if (fields.size() > 4) {
				std::vector<std::string> remain(fields.begin() + 4, fields.end());
				variable.comment = JoinSnapshotFields(remain);
			}
			outSnapshot.vars.push_back(std::move(variable));
			++index;
			continue;
		}
		if (StartsWith(trimmed, ".子程序")) {
			SnapshotMethodDef method;
			ParseDefinitionFieldsForSnapshot(trimmed, "子程序", fields);
			method.name = GetSnapshotFieldOrEmpty(fields, 0);
			method.returnTypeName = GetSnapshotFieldOrEmpty(fields, 1);
			method.isPublic = GetSnapshotFieldOrEmpty(fields, 2) == "公开";
			if (fields.size() > 3) {
				std::vector<std::string> remain(fields.begin() + 3, fields.end());
				method.comment = JoinSnapshotFields(remain);
			}
			++index;

			while (index < page.lines.size()) {
				const std::string line = TrimAsciiCopy(page.lines[index]);
				if (StartsWith(line, ".参数")) {
					ParseDefinitionFieldsForSnapshot(line, "参数", fields);
					SnapshotVariableDef variable;
					variable.name = GetSnapshotFieldOrEmpty(fields, 0);
					variable.typeName = GetSnapshotFieldOrEmpty(fields, 1);
					variable.flagsText = GetSnapshotFieldOrEmpty(fields, 2);
					if (fields.size() > 3) {
						std::vector<std::string> remain(fields.begin() + 3, fields.end());
						variable.comment = JoinSnapshotFields(remain);
					}
					method.params.push_back(std::move(variable));
					++index;
					continue;
				}
				if (StartsWith(line, ".局部变量")) {
					ParseDefinitionFieldsForSnapshot(line, "局部变量", fields);
					SnapshotVariableDef variable;
					variable.name = GetSnapshotFieldOrEmpty(fields, 0);
					variable.typeName = GetSnapshotFieldOrEmpty(fields, 1);
					variable.flagsText = GetSnapshotFieldOrEmpty(fields, 2);
					variable.arrayText = GetSnapshotFieldOrEmpty(fields, 3);
					if (fields.size() > 4) {
						std::vector<std::string> remain(fields.begin() + 4, fields.end());
						variable.comment = JoinSnapshotFields(remain);
					}
					method.locals.push_back(std::move(variable));
					++index;
					continue;
				}
				break;
			}

			while (index < page.lines.size()) {
				const std::string line = page.lines[index];
				const std::string trimmedLine = TrimAsciiCopy(line);
				if (StartsWith(trimmedLine, ".子程序")) {
					break;
				}
				method.bodyLines.push_back(line);
				++index;
			}
			outSnapshot.methods.push_back(std::move(method));
			continue;
		}
		++index;
	}
	return true;
}

std::string BuildItemKey(
	const std::string& prefix,
	const std::string& rawName,
	std::unordered_map<std::string, int>& counters)
{
	std::string logicalName = TrimAsciiCopy(rawName);
	if (logicalName.empty()) {
		logicalName = prefix;
	}

	const std::string baseKey = prefix + ":" + logicalName;
	int& counter = counters[baseKey];
	++counter;
	if (counter == 1) {
		return baseKey;
	}
	return baseKey + "#" + std::to_string(counter);
}

std::string FindCodePageNameById(const ProgramSection& program, const std::int32_t id)
{
	for (const auto& item : program.codePages) {
		if (item.header.dwId == id) {
			return item.name;
		}
	}
	return std::string();
}

std::string BuildFolderKey(const std::int32_t folderKey)
{
	return "folder:" + std::to_string(folderKey);
}

std::string BuildRelativePath(
	const std::unordered_map<std::int32_t, const FolderInfo*>& folderByKey,
	const std::int32_t folderKey,
	const std::string& baseDir,
	const std::string& fileName)
{
	std::vector<std::string> parts;
	parts.push_back(baseDir);

	std::vector<std::string> folderNames;
	std::int32_t currentKey = folderKey;
	while (currentKey != 0) {
		const auto it = folderByKey.find(currentKey);
		if (it == folderByKey.end() || it->second == nullptr) {
			break;
		}
		folderNames.push_back(TrimAsciiCopy(it->second->name));
		currentKey = it->second->parentKey;
	}
	std::reverse(folderNames.begin(), folderNames.end());
	for (const auto& item : folderNames) {
		if (!item.empty()) {
			parts.push_back(item);
		}
	}
	parts.push_back(fileName);
	return JoinStrings(parts, "/");
}

bool BuildBundleFromSections(
	const ModuleSections& sections,
	const std::string& sourcePath,
	const GenerateOptions& requestedOptions,
	ProjectBundle& outBundle,
	bool reportParseErrors)
{
	runtime_logger::OperationStageTimer timer("build_bundle", sourcePath);
	Document document;
	GenerateOptions options = requestedOptions;
	options.includeImportedPages = true;
	const AnonymousTypeHints anonymousTypeHints = BuildAnonymousTypeHints(sections, sourcePath);
	SymbolResolver resolver(
		sections.program,
		sections.resources,
		sourcePath,
		&sections.losable.removedDefinedItems,
		&options.supportLibrarySearchDirectories,
		options.restrictSupportLibrarySearch);
	timer.Record("prepare_symbols");
	if (!BuildDocumentWithResolver(sections, sourcePath, options, document, anonymousTypeHints, resolver)) {
		return false;
	}
	timer.Record("document");
	Document displayedDocument;
	displayedDocument.dependencies = document.dependencies;
	resolver.SetIdeDisplay(true);
	BuildProgramPages(sections, anonymousTypeHints, options, displayedDocument, resolver);
	resolver.SetIdeDisplay(false);
	size_t displayedPageIndex = 0;

	ProjectBundle bundle;
	bundle.sourcePath = sourcePath;
	bundle.nativeNames = resolver.NativeNames();
	bundle.nativeControlOwners = resolver.ControlOwners();
	bundle.sourceFileKind = DetectSourceFileKindFromPath(sourcePath);
	bundle.projectName = document.projectName;
	bundle.projectNameStored = sections.hasUserInfo && !TrimAsciiCopy(sections.userInfo.programName).empty();
	bundle.versionText = document.versionText;
	if (sections.hasSystemInfo) {
		bundle.systemInfo = sections.systemInfo;
		bundle.projectSubsystem = GetProjectSubsystem(sections.systemInfo);
	}
	bundle.dependencies = document.dependencies;
	for (const auto& page : sections.program.codePages)
		bundle.nativeClassOrder.push_back(page.header.dwId);
	const auto rememberPlaceholder = [&](std::int32_t id, const char* prefix) {
		const auto& display = resolver.ResolveUserName(id);
		if (display == prefix + std::to_string(static_cast<std::uint32_t>(id)))
			bundle.nativePlaceholderNames.emplace(id, display);
	};
	for (const auto& method : sections.program.functions) {
		bundle.nativeMethodOrder.push_back(method.header.dwId);
		if (method.name.empty()) rememberPlaceholder(method.header.dwId, "匿名子程序_");
		for (const auto& local : method.locals)
			if (local.name.empty()) rememberPlaceholder(local.marker, "匿名局部变量_");
	}
	for (const auto& item : sections.program.dataTypes)
		bundle.nativeStructOrder.push_back(item.header.dwId);
	for (const auto& item : sections.program.dlls)
		bundle.nativeDllOrder.push_back(item.header.dwId);
	const auto hiddenVariable = [](const VariableInfo& source) {
		NativeDependencyVariableSymbol item;
		item.id = source.marker;
		item.dataType = source.dataType;
		item.attr = source.attr;
		item.arrayBounds = source.arrayBounds;
		item.name = source.name;
		item.comment = source.comment;
		return item;
	};
	for (const auto& source : sections.program.dataTypes) {
		if (!IsStructHidden(source)) continue;
		NativeDependencyStructSymbol item;
		item.id = source.header.dwId;
		item.memoryAddress = source.header.dwUnk;
		item.name = source.name;
		item.attr = source.attr;
		item.comment = source.comment;
		for (const auto& member : source.members) item.members.push_back(hiddenVariable(member));
		bundle.nativeHiddenStructs.push_back(std::move(item));
	}
	for (const auto& source : sections.program.dlls) {
		if (!IsDllHidden(source)) continue;
		NativeDependencyDllSymbol item;
		item.id = source.header.dwId;
		item.memoryAddress = source.header.dwUnk;
		item.name = source.name;
		item.attr = source.attr;
		item.returnType = source.returnType;
		item.comment = source.comment;
		item.fileName = source.fileName;
		item.commandName = source.commandName;
		for (const auto& param : source.params) item.params.push_back(hiddenVariable(param));
		bundle.nativeHiddenDlls.push_back(std::move(item));
	}
	bundle.nativeProgramHeader = BundleNativeProgramHeaderSnapshot{
		sections.program.header.versionFlag1,
		sections.program.header.unk1,
		sections.program.header.unk2_1,
		sections.program.header.unk2_2,
		sections.program.header.unk2_3,
		sections.program.header.supportLibraryInfo,
		sections.program.header.flag1,
		sections.program.header.flag2,
		sections.program.header.unk3Op,
		sections.program.header.icon,
		sections.program.header.debugCommandLine
	};
	std::vector<EComDependencyRecord> dependencyRecords;
	(void)ParseEComDependencies(sections.ecomSectionBytes, dependencyRecords);
	bundle.publicHeaderText = BuildPublicHeaderText(
		sections,
		sourcePath,
		dependencyRecords,
		anonymousTypeHints,
		options,
		resolver);
	timer.Record("public_header");

	std::unordered_map<std::int32_t, std::string> itemKeys;
	std::unordered_map<std::string, int> keyCounters;
	for (const auto& pageInfo : sections.program.codePages) {
		const auto functions = resolver.CollectPageFunctions(pageInfo);
		if (!ShouldKeepPage(sections, dependencyRecords, pageInfo, functions, options)) {
			continue;
		}
		itemKeys.insert_or_assign(
			pageInfo.header.dwId,
			BuildItemKey("class", ResolveProgramPageLogicalName(sections.program, pageInfo, resolver), keyCounters));
	}
	for (const auto& item : sections.program.globals) {
		if (IsGlobalHidden(item) || IsDependencyDefinedId(dependencyRecords, item.marker)) {
			continue;
		}
		itemKeys.insert_or_assign(
			item.marker,
			BuildItemKey("global", resolver.ResolveUserName(item.marker), keyCounters));
	}
	for (const auto& item : sections.program.dataTypes) {
		if ((IsTxt2EPlaceholderStruct(item) && !options.includeImportedFunctions) ||
			(IsStructHidden(item) && !options.includeImportedFunctions) ||
			IsDependencyDefinedId(dependencyRecords, item.header.dwId)) {
			continue;
		}
		itemKeys.insert_or_assign(
			item.header.dwId,
			BuildItemKey("struct", resolver.ResolveUserName(item.header.dwId), keyCounters));
	}
	for (const auto& item : sections.program.dlls) {
		if (IsDllHidden(item) || IsDependencyDefinedId(dependencyRecords, item.header.dwId)) {
			continue;
		}
		itemKeys.insert_or_assign(
			item.header.dwId,
			BuildItemKey("dll", resolver.ResolveUserName(item.header.dwId), keyCounters));
	}
	for (const auto& item : sections.resources.constants) {
		if (IsConstantHidden(item) || IsDependencyDefinedId(dependencyRecords, item.marker)) {
			continue;
		}
		const std::string prefix = item.pageType == kConstPageImage ? "image" : (item.pageType == kConstPageSound ? "sound" : "constant");
		itemKeys.insert_or_assign(
			item.marker,
			BuildItemKey(prefix, resolver.ResolveUserName(item.marker), keyCounters));
	}
	for (const auto& item : sections.resources.forms) {
		itemKeys.insert_or_assign(
			item.header.dwId,
			BuildItemKey("form", resolver.ResolveUserName(item.header.dwId), keyCounters));
	}

	std::unordered_map<std::int32_t, const FolderInfo*> folderByKey;
	std::unordered_map<std::int32_t, std::int32_t> itemFolderKey;
	for (const auto& folder : sections.folders.folders) {
		folderByKey.insert_or_assign(folder.key, &folder);
		for (const auto child : folder.children) {
			if ((child & epl_system_id::kMaskType) != 0) {
				itemFolderKey.insert_or_assign(child, folder.key);
			}
		}
	}

	std::unordered_set<std::string> usedRelativePaths;
	ReserveBundleRelativePaths(usedRelativePaths);

	size_t programPageIndex = 0;
	size_t formXmlIndex = 0;
	for (const auto& page : document.pages) {
		if (page.typeName == "程序集") {
			while (programPageIndex < sections.program.codePages.size()) {
				const auto& candidate = sections.program.codePages[programPageIndex];
				const auto functions = resolver.CollectPageFunctions(candidate);
				if (ShouldKeepPage(sections, dependencyRecords, candidate, functions, options)) {
					break;
				}
				++programPageIndex;
			}
			if (programPageIndex >= sections.program.codePages.size()) {
				continue;
			}

			const auto& pageInfo = sections.program.codePages[programPageIndex++];
			const auto functions = resolver.CollectPageFunctions(pageInfo);
			BundleSourceFile file;
			file.key = itemKeys[pageInfo.header.dwId];
			file.logicalName = TrimAsciiCopy(page.name);
			if (file.logicalName.empty()) {
				file.logicalName = ResolveProgramPageLogicalName(sections.program, pageInfo, resolver);
			}
			file.relativePath = MakeUniqueRelativePath(
				BuildRelativePath(
					folderByKey,
					itemFolderKey.contains(pageInfo.header.dwId) ? itemFolderKey[pageInfo.header.dwId] : 0,
					"src",
					file.logicalName + ".txt"),
				usedRelativePaths);
			file.content = JoinPageLines(page.lines);
			file.identityDisplay = JoinPageLines(displayedDocument.pages.at(displayedPageIndex++).lines);
			bundle.sourceFiles.push_back(std::move(file));

			SnapshotClassDef pageSnapshot;
			const bool hasPageSnapshot = TryBuildProgramPageSnapshot(page, pageSnapshot);
			BundleNativeSourceFileSnapshot snapshot;
			snapshot.contentDigest = ComputeTextDigest(bundle.sourceFiles.back().content);
			if (hasPageSnapshot) {
				snapshot.classShapeDigest = ComputeSnapshotClassShapeDigest(pageSnapshot);
			}
			snapshot.classId = pageInfo.header.dwId;
			snapshot.classMemoryAddress = pageInfo.header.dwUnk;
			snapshot.formId = pageInfo.unk1;
			snapshot.baseClass = pageInfo.baseClass;
			for (const auto& pageVar : pageInfo.pageVars) {
				snapshot.classVarIds.push_back(pageVar.marker);
				snapshot.classVarTypes.push_back(pageVar.dataType);
			}
			for (const auto* functionInfo : functions) {
				if (functionInfo == nullptr || !ShouldKeepFunction(sections, dependencyRecords, pageInfo, *functionInfo, options)) {
					continue;
				}
				BundleNativeMethodSnapshot methodSnapshot;
				if (hasPageSnapshot && snapshot.methods.size() < pageSnapshot.methods.size()) {
					const auto& methodTextSnapshot = pageSnapshot.methods[snapshot.methods.size()];
					methodSnapshot.name = methodTextSnapshot.name;
					methodSnapshot.textDigest = ComputeSnapshotMethodDigest(methodTextSnapshot);
				}
				methodSnapshot.id = functionInfo->header.dwId;
				if (const auto error = page.nativeParseErrors.find(methodSnapshot.id); error != page.nativeParseErrors.end()) {
					methodSnapshot.nativeParseError = error->second;
					if (reportParseErrors) {
						AddRuntimeWarning("native_parse_failed: file=" +
							PathToUtf8(std::filesystem::path(bundle.sourceFiles.back().relativePath)) +
							", method=" + PathToUtf8(std::filesystem::path(resolver.ResolveUserName(methodSnapshot.id))) +
							", reason=" + NormalizeDiagnosticUtf8(error->second) + ", source=" + sourcePath);
					}
				}
				methodSnapshot.memoryAddress = functionInfo->header.dwUnk;
				methodSnapshot.attr = functionInfo->attr;
				methodSnapshot.returnType = functionInfo->returnType;
				methodSnapshot.unresolvedVariables = resolver.UnresolvedVariables(functionInfo->header.dwId);
				methodSnapshot.bindings = resolver.TakeBindings(functionInfo->header.dwId);
				methodSnapshot.identityReferences = resolver.IdentityReferences(functionInfo->header.dwId);
				for (const auto& param : functionInfo->params) {
					methodSnapshot.paramIds.push_back(param.marker);
					methodSnapshot.paramTypes.push_back(param.dataType);
				}
				for (const auto& local : functionInfo->locals) {
					methodSnapshot.localIds.push_back(local.marker);
					methodSnapshot.localTypes.push_back(local.dataType);
				}
				methodSnapshot.lineOffset = functionInfo->lineOffset;
				methodSnapshot.blockOffset = functionInfo->blockOffset;
				methodSnapshot.methodReference = functionInfo->methodReference;
				methodSnapshot.variableReference = functionInfo->variableReference;
				methodSnapshot.constantReference = functionInfo->constantReference;
				methodSnapshot.expressionData = functionInfo->expressionData;
				snapshot.methods.push_back(std::move(methodSnapshot));
			}
			bundle.nativeSourceSnapshots.push_back(std::move(snapshot));
		}
		else if (page.typeName == "全局变量") {
			bundle.globalText = JoinPageLines(page.lines);
			for (const auto& item : sections.program.globals) {
				if (IsGlobalHidden(item) || IsDependencyDefinedId(dependencyRecords, item.marker)) {
					continue;
				}
				BundleNativeGlobalSnapshot snapshot;
				snapshot.name = TrimAsciiCopy(resolver.ResolveUserName(item.marker));
				snapshot.textDigest = ComputeGlobalSnapshotDigest(item, resolver);
				snapshot.id = item.marker;
				snapshot.dataType = item.dataType;
				bundle.nativeGlobalSnapshots.push_back(std::move(snapshot));
			}
		}
		else if (page.typeName == "自定义数据类型") {
			bundle.dataTypeText = JoinPageLines(page.lines);
			for (const auto& item : sections.program.dataTypes) {
				if (IsTxt2EPlaceholderStruct(item) ||
					IsStructHidden(item) ||
					IsDependencyDefinedId(dependencyRecords, item.header.dwId)) {
					continue;
				}
				BundleNativeStructSnapshot snapshot;
				snapshot.symbolName = item.originalName.empty()
					? resolver.ResolveDeclarationName(item.name, item.comment, item.header.dwId) : item.originalName;
				snapshot.name = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
				snapshot.textDigest = ComputeStructSnapshotDigest(item, resolver, anonymousTypeHints);
				snapshot.id = item.header.dwId;
				snapshot.memoryAddress = item.header.dwUnk;
				for (const auto& member : item.members) {
					snapshot.memberIds.push_back(member.marker);
					snapshot.memberTypes.push_back(member.dataType);
				}
				bundle.nativeStructSnapshots.push_back(std::move(snapshot));
			}
		}
		else if (page.typeName == "DLL命令") {
			bundle.dllDeclareText = JoinPageLines(page.lines);
			for (const auto& item : sections.program.dlls) {
				if (IsDllHidden(item) || IsDependencyDefinedId(dependencyRecords, item.header.dwId)) {
					continue;
				}
				BundleNativeDllSnapshot snapshot;
				snapshot.name = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
				snapshot.textDigest = ComputeDllSnapshotDigest(item, resolver, anonymousTypeHints);
				snapshot.id = item.header.dwId;
				snapshot.memoryAddress = item.header.dwUnk;
				snapshot.returnType = item.returnType;
				for (const auto& param : item.params) {
					snapshot.paramIds.push_back(param.marker);
					snapshot.paramTypes.push_back(param.dataType);
				}
				bundle.nativeDllSnapshots.push_back(std::move(snapshot));
			}
		}
		else if (page.typeName == "常量资源") {
			bundle.constantText = JoinPageLines(page.lines);
			for (const auto& item : sections.resources.constants) {
				if (item.pageType != kConstPageValue ||
					item.valueText == "<图片>" ||
					item.valueText == "<声音>" ||
					IsConstantHidden(item) ||
					IsDependencyDefinedId(dependencyRecords, item.marker)) {
					continue;
				}
				BundleNativeConstantSnapshot snapshot;
				snapshot.name = TrimAsciiCopy(resolver.ResolveUserName(item.marker));
				snapshot.textDigest = ComputeConstantSnapshotDigest(item, resolver);
				snapshot.id = item.marker;
				snapshot.pageType = static_cast<std::int32_t>(item.pageType);
				bundle.nativeConstantSnapshots.push_back(std::move(snapshot));
			}
		}
	}

	for (const auto& formXml : document.formXmls) {
		if (formXmlIndex >= sections.resources.forms.size()) {
			continue;
		}

		const auto& form = sections.resources.forms[formXmlIndex++];
		BundleFormFile file;
		file.key = itemKeys[form.header.dwId];
		file.logicalName = TrimAsciiCopy(formXml.name);
		if (file.logicalName.empty()) {
			file.logicalName = TrimAsciiCopy(resolver.ResolveUserName(form.header.dwId));
		}
		file.relativePath = MakeUniqueRelativePath(
			BuildRelativePath(
				folderByKey,
				itemFolderKey.contains(form.header.dwId) ? itemFolderKey[form.header.dwId] : 0,
				"src",
				file.logicalName + ".xml"),
			usedRelativePaths);
		file.xmlText = JoinPageLines(formXml.lines);
		bundle.formFiles.push_back(std::move(file));

		const auto classKeyIt = itemKeys.find(form.unknown2);
		if (classKeyIt != itemKeys.end()) {
			WindowBinding binding;
			binding.formName = TrimAsciiCopy(resolver.ResolveUserName(form.header.dwId));
			binding.className = TrimAsciiCopy(resolver.ResolveUserName(form.unknown2));
			if (!binding.className.empty()) {
				bundle.windowBindings.push_back(std::move(binding));
			}
		}
	}

	for (const auto& item : sections.resources.constants) {
		if ((item.pageType != kConstPageImage && item.pageType != kConstPageSound) ||
			IsConstantHidden(item) ||
			IsDependencyDefinedId(dependencyRecords, item.marker)) {
			continue;
		}

		BundleBinaryResource resource;
		resource.kind = item.pageType == kConstPageImage ? BundleResourceKind::Image : BundleResourceKind::Sound;
		resource.key = itemKeys[item.marker];
		resource.logicalName = TrimAsciiCopy(resolver.ResolveUserName(item.marker));
		resource.relativePath = MakeUniqueRelativePath(
			JoinStrings(
				{
					item.pageType == kConstPageImage ? "image" : "audio",
					resource.logicalName + ".bin",
				},
				"/"),
			usedRelativePaths);
		resource.comment = TrimAsciiCopy(item.comment);
		resource.isPublic = (item.attr & 0x2) != 0;
		resource.data = item.rawData;
		bundle.resources.push_back(std::move(resource));

		BundleNativeConstantSnapshot snapshot;
		snapshot.name = TrimAsciiCopy(resolver.ResolveUserName(item.marker));
		snapshot.key = itemKeys[item.marker];
		snapshot.textDigest = ComputeResourceSnapshotDigest(item, resolver);
		snapshot.id = item.marker;
		snapshot.pageType = static_cast<std::int32_t>(item.pageType);
		bundle.nativeConstantSnapshots.push_back(std::move(snapshot));
	}

	std::unordered_set<std::string> assignedChildKeys;
	bundle.folderAllocatedKey = sections.folders.allocatedKey;
	for (const auto& folder : sections.folders.folders) {
		BundleFolder bundleFolder;
		bundleFolder.key = folder.key;
		bundleFolder.parentKey = folder.parentKey;
		bundleFolder.expand = folder.expand;
		bundleFolder.name = TrimAsciiCopy(folder.name);
		for (const auto child : folder.children) {
			if ((child & epl_system_id::kMaskType) == 0) {
				const std::string childKey = BuildFolderKey(child);
				bundleFolder.childKeys.push_back(childKey);
				assignedChildKeys.insert(childKey);
				continue;
			}
			if (const auto it = itemKeys.find(child); it != itemKeys.end()) {
				bundleFolder.childKeys.push_back(it->second);
				assignedChildKeys.insert(it->second);
			}
		}
		bundle.folders.push_back(std::move(bundleFolder));
		if (folder.parentKey == 0) {
			bundle.rootChildKeys.push_back(BuildFolderKey(folder.key));
		}
	}

	const auto appendRootItemKey = [&](const std::int32_t id) {
		const auto it = itemKeys.find(id);
		if (it == itemKeys.end() || assignedChildKeys.contains(it->second)) {
			return;
		}
		bundle.rootChildKeys.push_back(it->second);
	};

	for (const auto& item : sections.program.codePages) {
		const auto functions = resolver.CollectPageFunctions(item);
		if (!ShouldKeepPage(sections, dependencyRecords, item, functions, options)) {
			continue;
		}
		appendRootItemKey(item.header.dwId);
	}
	for (const auto& item : sections.resources.forms) {
		appendRootItemKey(item.header.dwId);
	}
	for (const auto& item : sections.program.dataTypes) {
		if ((IsTxt2EPlaceholderStruct(item) && !options.includeImportedFunctions) ||
			IsStructHidden(item) ||
			IsDependencyDefinedId(dependencyRecords, item.header.dwId)) {
			continue;
		}
		appendRootItemKey(item.header.dwId);
	}
	for (const auto& item : sections.program.dlls) {
		if (IsDllHidden(item) || IsDependencyDefinedId(dependencyRecords, item.header.dwId)) {
			continue;
		}
		appendRootItemKey(item.header.dwId);
	}
	for (const auto& item : sections.program.globals) {
		if (IsGlobalHidden(item) || IsDependencyDefinedId(dependencyRecords, item.marker)) {
			continue;
		}
		appendRootItemKey(item.marker);
	}
	for (const auto& item : sections.resources.constants) {
		if (IsConstantHidden(item) || IsDependencyDefinedId(dependencyRecords, item.marker)) {
			continue;
		}
		appendRootItemKey(item.marker);
	}

	outBundle = std::move(bundle);
	timer.Record("assemble_snapshots");
	return true;
}

class BundleDigestWriter {
public:
	void WriteBool(const bool value)
	{
		WriteU8(value ? 1 : 0);
	}

	void WriteI32(const std::int32_t value)
	{
		WriteRaw(&value, sizeof(value));
	}

	void WriteU64(const std::uint64_t value)
	{
		WriteRaw(&value, sizeof(value));
	}

	void WriteU8(const std::uint8_t value)
	{
		WriteRaw(&value, sizeof(value));
	}

	void WriteString(const std::string& value)
	{
		WriteU64(static_cast<std::uint64_t>(value.size()));
		if (!value.empty()) {
			WriteRaw(value.data(), value.size());
		}
	}

	void WriteBytes(const std::vector<std::uint8_t>& value)
	{
		WriteU64(static_cast<std::uint64_t>(value.size()));
		if (!value.empty()) {
			WriteRaw(value.data(), value.size());
		}
	}

	std::string FinishHex() const
	{
		std::ostringstream stream;
		stream << std::hex << std::uppercase << std::setfill('0') << std::setw(16) << m_hash;
		return stream.str();
	}

private:
	void WriteRaw(const void* data, const size_t size)
	{
		const auto* bytes = static_cast<const std::uint8_t*>(data);
		for (size_t index = 0; index < size; ++index) {
			m_hash ^= bytes[index];
			m_hash *= 1099511628211ull;
		}
	}

	std::uint64_t m_hash = 14695981039346656037ull;
};

}  // namespace

namespace {

std::mutex g_runtimeWarningMutex;
std::vector<std::string> g_runtimeWarnings;
std::unordered_set<std::string> g_runtimeWarningSet;

}  // namespace

bool EncodeSourceBytesForWrite(
	const std::vector<std::uint8_t>& inputBytes,
	const WriteOptions& writeOptions,
	std::vector<std::uint8_t>& outBytes,
	std::string* outError)
{
	if (outError != nullptr) {
		outError->clear();
	}

	if (writeOptions.password.empty()) {
		outBytes = inputBytes;
		return true;
	}

	if (inputBytes.size() < sizeof(std::uint32_t) * 2) {
		if (outError != nullptr) {
			*outError = "encrypt_source_body_too_small";
		}
		return false;
	}
	if (ReadLeU32(inputBytes.data()) == kMagicEncryptedSource) {
		if (outError != nullptr) {
			*outError = "encrypt_source_input_already_encrypted";
		}
		return false;
	}
	if (ReadLeU32(inputBytes.data()) != kMagicFileHeader1 ||
		ReadLeU32(inputBytes.data() + sizeof(std::uint32_t)) != kMagicFileHeader2) {
		if (outError != nullptr) {
			*outError = "encrypt_source_body_header_invalid";
		}
		return false;
	}

	std::vector<std::uint8_t> secretId;
	std::vector<std::uint8_t> iv;
	if (!BuildEncryptedSecretId(writeOptions.password, writeOptions.encryptAsEc, secretId, iv, outError)) {
		return false;
	}

	std::vector<std::uint8_t> bodyBytes = inputBytes;
	if (writeOptions.encryptAsEc && !DenormalizeEcModuleBytesForEncryption(bodyBytes, outError)) {
		return false;
	}

	const std::vector<std::uint8_t> hintBytes(
		writeOptions.passwordHint.begin(),
		writeOptions.passwordHint.end());
	const std::uint32_t type = writeOptions.encryptAsEc
		? kMagicEncryptedSourceTypeEC
		: kMagicEncryptedSourceTypeEStd;

	outBytes.clear();
	outBytes.reserve(
		sizeof(std::uint32_t) * (writeOptions.encryptAsEc ? 3 : 2) +
		hintBytes.size() +
		secretId.size() +
		bodyBytes.size());
	WriteLeU32(outBytes, kMagicEncryptedSource);
	WriteLeU32(outBytes, type);
	if (writeOptions.encryptAsEc) {
		if (hintBytes.size() > static_cast<size_t>((std::numeric_limits<std::int32_t>::max)())) {
			if (outError != nullptr) {
				*outError = "encrypt_source_hint_too_large";
			}
			return false;
		}
		WriteLeU32(outBytes, static_cast<std::uint32_t>(hintBytes.size()));
		outBytes.insert(outBytes.end(), hintBytes.begin(), hintBytes.end());
	}
	outBytes.insert(outBytes.end(), secretId.begin(), secretId.end());
	outBytes.insert(outBytes.end(), bodyBytes.begin(), bodyBytes.end());

	const size_t overtLength =
		sizeof(std::uint32_t) * (writeOptions.encryptAsEc ? 3 : 2) +
		(writeOptions.encryptAsEc ? hintBytes.size() : 0);
	if (writeOptions.encryptAsEc) {
		ApplyEcTransform(outBytes, overtLength, secretId, iv);
	}
	else {
		ApplyEStdTransform(outBytes, overtLength, secretId, iv);
	}
	return true;
}

void ClearRuntimeWarnings()
{
	std::lock_guard<std::mutex> lock(g_runtimeWarningMutex);
	g_runtimeWarnings.clear();
	g_runtimeWarningSet.clear();
}

void AddRuntimeWarning(const std::string& warning)
{
	if (warning.empty()) {
		return;
	}
	std::lock_guard<std::mutex> lock(g_runtimeWarningMutex);
	if (!g_runtimeWarningSet.insert(warning).second) {
		return;
	}
	g_runtimeWarnings.push_back(warning);
	runtime_logger::Write(runtime_logger::Level::Warning, warning);
}

std::vector<std::string> ConsumeRuntimeWarnings()
{
	std::lock_guard<std::mutex> lock(g_runtimeWarningMutex);
	std::vector<std::string> warnings = std::move(g_runtimeWarnings);
	g_runtimeWarnings.clear();
	g_runtimeWarningSet.clear();
	return warnings;
}

bool CaptureNativeSectionSnapshots(
	const std::vector<std::uint8_t>& inputBytes,
	std::vector<NativeSectionSnapshot>& outSnapshots,
	std::string* outError)
{
	return CaptureNativeSectionSnapshotsInternal(inputBytes, outSnapshots, outError);
}

bool ExtractNativeDependencySymbols(
	const std::vector<std::uint8_t>& inputBytes,
	std::vector<NativeDependencySymbolRecord>& outRecords,
	std::string* outError)
{
	outRecords.clear();
	if (outError != nullptr) {
		outError->clear();
	}

	ModuleSections sections;
	if (!ParseModuleSectionsFromBytes(inputBytes, sections, outError)) {
		return false;
	}

	std::vector<EComDependencyRecord> dependencyRecords;
	if (!ParseEComDependencies(sections.ecomSectionBytes, dependencyRecords)) {
		if (outError != nullptr) {
			*outError = "parse_ecom_dependencies_failed";
		}
		return false;
	}
	if (dependencyRecords.empty()) {
		return true;
	}

	outRecords.reserve(dependencyRecords.size());
	for (const auto& record : dependencyRecords) {
		NativeDependencySymbolRecord item;
		item.name = record.name;
		item.path = record.path;
		item.fileSize = record.fileSize;
		item.fileTime = record.fileTime;
		item.reExport = record.reExport;
		item.definedIds.reserve(record.definedIds.size());
		for (const auto& range : record.definedIds) {
			if (range.count > 0) {
				item.definedIds.push_back(DependencyDefinedIdRange{
					range.start,
					range.count,
				});
			}
		}
		outRecords.push_back(std::move(item));
	}

	const auto findRecordIndexById = [&](const std::int32_t id) -> size_t {
		if ((id & epl_system_id::kMaskType) == 0) {
			return dependencyRecords.size();
		}
		const auto isClassLikeType = [](const std::int32_t type) {
			return type == epl_system_id::kTypeClass ||
				type == epl_system_id::kTypeStaticClass ||
				type == epl_system_id::kTypeFormClass;
		};
		const std::int32_t idNum = id & epl_system_id::kMaskNum;
		const std::int32_t idType = epl_system_id::GetType(id);
		for (size_t recordIndex = 0; recordIndex < dependencyRecords.size(); ++recordIndex) {
			for (const auto& range : dependencyRecords[recordIndex].definedIds) {
				if (range.count <= 0) {
					continue;
				}
				const std::int32_t rangeType = epl_system_id::GetType(range.start);
				if (rangeType != idType &&
					!(rangeType == epl_system_id::kTypeClass && isClassLikeType(idType))) {
					continue;
				}
				const std::int32_t startNum = range.start & epl_system_id::kMaskNum;
				if (idNum >= startNum && idNum < startNum + range.count) {
					return recordIndex;
				}
			}
		}
		return dependencyRecords.size();
	};

	SymbolResolver resolver(
		sections.program,
		sections.resources,
		std::string(),
		&sections.losable.removedDefinedItems);
	const auto variableIdentity = [&resolver](const VariableInfo& variable) {
		NativeDependencyVariableSymbol identity;
		identity.id = variable.marker;
		identity.dataType = variable.dataType;
		identity.attr = variable.attr;
		identity.arrayBounds = variable.arrayBounds;
		identity.name = TrimAsciiCopy(resolver.ResolveUserName(variable.marker));
		identity.comment = variable.comment;
		return identity;
	};
	std::unordered_map<std::int32_t, std::string> classNamesById;
	for (const auto& page : sections.program.codePages) {
		classNamesById.insert_or_assign(page.header.dwId, TrimAsciiCopy(resolver.ResolveUserName(page.header.dwId)));
		const size_t recordIndex = findRecordIndexById(page.header.dwId);
		if (recordIndex >= outRecords.size()) {
			continue;
		}

		NativeDependencyClassSymbol classSymbol;
		classSymbol.id = page.header.dwId;
		classSymbol.memoryAddress = page.header.dwUnk;
		classSymbol.baseClass = page.baseClass;
		classSymbol.name = classNamesById[page.header.dwId];
		for (const auto& variable : page.pageVars) classSymbol.variables.push_back(variableIdentity(variable));
		outRecords[recordIndex].classes.push_back(std::move(classSymbol));
	}

	for (const auto& dataType : sections.program.dataTypes) {
		const size_t recordIndex = findRecordIndexById(dataType.header.dwId);
		if (recordIndex >= outRecords.size()) {
			continue;
		}

		NativeDependencyStructSymbol structSymbol;
		structSymbol.id = dataType.header.dwId;
		structSymbol.memoryAddress = dataType.header.dwUnk;
		structSymbol.name = TrimAsciiCopy(resolver.ResolveUserName(dataType.header.dwId));
		structSymbol.memberIds.reserve(dataType.members.size());
		for (const auto& member : dataType.members) {
			structSymbol.memberIds.push_back(member.marker);
			structSymbol.members.push_back(variableIdentity(member));
		}
		outRecords[recordIndex].structs.push_back(std::move(structSymbol));
	}

	for (const auto& dll : sections.program.dlls) {
		const auto index = findRecordIndexById(dll.header.dwId);
		if (index >= outRecords.size()) continue;
		NativeDependencyDllSymbol symbol;
		symbol.id = dll.header.dwId;
		symbol.memoryAddress = dll.header.dwUnk;
		symbol.attr = dll.attr;
		symbol.returnType = dll.returnType;
		symbol.name = dll.name;
		symbol.comment = dll.comment;
		symbol.fileName = dll.fileName;
		symbol.commandName = dll.commandName;
		for (const auto& param : dll.params) symbol.params.push_back(variableIdentity(param));
		outRecords[index].dlls.push_back(std::move(symbol));
	}

	for (const auto& function : sections.program.functions) {
		const size_t recordIndex = findRecordIndexById(function.header.dwId);
		if (recordIndex >= outRecords.size()) {
			continue;
		}

		NativeDependencyMethodSymbol methodSymbol;
		methodSymbol.id = function.header.dwId;
		methodSymbol.ownerClassId = function.ownerClass;
		methodSymbol.memoryAddress = function.header.dwUnk;
		methodSymbol.attr = function.attr;
		methodSymbol.returnType = function.returnType;
		if (const auto ownerIt = classNamesById.find(function.ownerClass); ownerIt != classNamesById.end()) {
			methodSymbol.ownerClassName = ownerIt->second;
		}
		methodSymbol.name = TrimAsciiCopy(resolver.ResolveUserName(function.header.dwId));
		methodSymbol.paramIds.reserve(function.params.size());
		methodSymbol.params.reserve(function.params.size());
		for (const auto& param : function.params) {
			methodSymbol.paramIds.push_back(param.marker);
			NativeDependencyMethodParamSymbol paramSymbol;
			paramSymbol.id = param.marker;
			paramSymbol.dataType = param.dataType;
			paramSymbol.attr = param.attr;
			paramSymbol.arrayBounds = param.arrayBounds;
			methodSymbol.params.push_back(std::move(paramSymbol));
		}
		methodSymbol.lineOffset = function.lineOffset;
		methodSymbol.blockOffset = function.blockOffset;
		methodSymbol.methodReference = function.methodReference;
		methodSymbol.variableReference = function.variableReference;
		methodSymbol.constantReference = function.constantReference;
		methodSymbol.expressionData = function.expressionData;
		outRecords[recordIndex].methods.push_back(std::move(methodSymbol));
	}

	for (const auto& constant : sections.resources.constants) {
		const size_t recordIndex = findRecordIndexById(constant.marker);
		if (recordIndex >= outRecords.size()) {
			continue;
		}
		const std::string name = TrimAsciiCopy(resolver.ResolveUserName(constant.marker));
		if (name.empty()) {
			continue;
		}
		NativeDependencyConstantSymbol constantSymbol;
		constantSymbol.id = constant.marker;
		constantSymbol.name = name;
		outRecords[recordIndex].constants.push_back(std::move(constantSymbol));
	}

	for (const auto& removedItem : sections.losable.removedDefinedItems) {
		const size_t recordIndex = findRecordIndexById(removedItem.id);
		if (recordIndex >= outRecords.size()) {
			continue;
		}

		const std::string name = TrimAsciiCopy(removedItem.name);
		if (name.empty()) {
			continue;
		}

		const std::int32_t idType = epl_system_id::GetType(removedItem.id);
		if (idType == epl_system_id::kTypeClass ||
			idType == epl_system_id::kTypeStaticClass ||
			idType == epl_system_id::kTypeFormClass) {
			const bool exists = std::any_of(
				outRecords[recordIndex].classes.begin(),
				outRecords[recordIndex].classes.end(),
				[&](const NativeDependencyClassSymbol& item) { return item.id == removedItem.id; });
			if (!exists) {
				NativeDependencyClassSymbol classSymbol;
				classSymbol.id = removedItem.id;
				classSymbol.name = name;
				outRecords[recordIndex].classes.push_back(std::move(classSymbol));
			}
		}
		else if (idType == epl_system_id::kTypeStruct) {
			const bool exists = std::any_of(
				outRecords[recordIndex].structs.begin(),
				outRecords[recordIndex].structs.end(),
				[&](const NativeDependencyStructSymbol& item) { return item.id == removedItem.id; });
			if (!exists) {
				NativeDependencyStructSymbol structSymbol;
				structSymbol.id = removedItem.id;
				structSymbol.name = name;
				outRecords[recordIndex].structs.push_back(std::move(structSymbol));
			}
		}
		else if (idType == epl_system_id::kTypeMethod) {
			const bool exists = std::any_of(
				outRecords[recordIndex].methods.begin(),
				outRecords[recordIndex].methods.end(),
				[&](const NativeDependencyMethodSymbol& item) { return item.id == removedItem.id; });
			if (!exists) {
				NativeDependencyMethodSymbol methodSymbol;
				methodSymbol.id = removedItem.id;
				methodSymbol.name = name;
				outRecords[recordIndex].methods.push_back(std::move(methodSymbol));
			}
		}
		else if (idType == epl_system_id::kTypeConstant ||
			idType == epl_system_id::kTypeImageResource ||
			idType == epl_system_id::kTypeSoundResource) {
			const bool exists = std::any_of(
				outRecords[recordIndex].constants.begin(),
				outRecords[recordIndex].constants.end(),
				[&](const NativeDependencyConstantSymbol& item) { return item.id == removedItem.id; });
			if (!exists) {
				NativeDependencyConstantSymbol constantSymbol;
				constantSymbol.id = removedItem.id;
				constantSymbol.name = name;
				outRecords[recordIndex].constants.push_back(std::move(constantSymbol));
			}
		}
	}

	return true;
}

std::string ComputeTextDigest(const std::string& text)
{
	BundleDigestWriter writer;
	writer.WriteString(text);
	return writer.FinishHex();
}

namespace {

std::string ComputeBundleDigestInternal(const ProjectBundle& bundle, const bool includeSourceFiles, const bool includeSystemInfo = true)
{
	BundleDigestWriter writer;
	writer.WriteString(bundle.projectName);
	writer.WriteString(bundle.versionText);
	writer.WriteI32(static_cast<std::int32_t>(bundle.projectSubsystem));

	writer.WriteU64(static_cast<std::uint64_t>(bundle.dependencies.size()));
	for (const auto& item : bundle.dependencies) {
		writer.WriteI32(item.kind == DependencyKind::ELib ? 0 : 1);
		writer.WriteString(item.name);
		writer.WriteString(item.fileName);
		writer.WriteString(item.guid);
		writer.WriteString(item.versionText);
		writer.WriteString(item.path);
		writer.WriteBool(item.reExport);
	}

	writer.WriteU64(includeSourceFiles ? static_cast<std::uint64_t>(bundle.sourceFiles.size()) : 0);
	if (includeSourceFiles) {
		for (const auto& item : bundle.sourceFiles) {
			writer.WriteString(item.key);
			writer.WriteString(item.logicalName);
			writer.WriteString(item.relativePath);
			writer.WriteString(item.content);
		}
	}

	writer.WriteU64(static_cast<std::uint64_t>(bundle.formFiles.size()));
	for (const auto& item : bundle.formFiles) {
		writer.WriteString(item.key);
		writer.WriteString(item.logicalName);
		writer.WriteString(item.relativePath);
		writer.WriteString(item.xmlText);
	}

	writer.WriteString(bundle.dataTypeText);
	writer.WriteString(bundle.dllDeclareText);
	writer.WriteString(bundle.constantText);
	writer.WriteString(bundle.globalText);

	writer.WriteU64(static_cast<std::uint64_t>(bundle.resources.size()));
	for (const auto& item : bundle.resources) {
		writer.WriteI32(item.kind == BundleResourceKind::Image ? 0 : 1);
		writer.WriteString(item.key);
		writer.WriteString(item.logicalName);
		writer.WriteString(item.relativePath);
		writer.WriteString(item.comment);
		writer.WriteBool(item.isPublic);
		writer.WriteBytes(item.data);
	}

	writer.WriteI32(bundle.folderAllocatedKey);
	writer.WriteU64(static_cast<std::uint64_t>(bundle.folders.size()));
	for (const auto& item : bundle.folders) {
		writer.WriteI32(item.key);
		writer.WriteI32(item.parentKey);
		writer.WriteBool(item.expand);
		writer.WriteString(item.name);
		writer.WriteU64(static_cast<std::uint64_t>(item.childKeys.size()));
		for (const auto& childKey : item.childKeys) {
			writer.WriteString(childKey);
		}
	}

	writer.WriteU64(static_cast<std::uint64_t>(bundle.rootChildKeys.size()));
	for (const auto& childKey : bundle.rootChildKeys) {
		writer.WriteString(childKey);
	}

	writer.WriteU64(static_cast<std::uint64_t>(bundle.windowBindings.size()));
	for (const auto& item : bundle.windowBindings) {
		writer.WriteString(item.formName);
		writer.WriteString(item.className);
	}
	if (includeSystemInfo) {
		writer.WriteBool(bundle.systemInfo.has_value());
		if (bundle.systemInfo) writer.WriteBytes(EncodeProjectSystemInfo(*bundle.systemInfo));
	}
	return writer.FinishHex();
}

}  // namespace

std::unordered_map<std::int32_t, std::string> ReadNativeDisplayNames(
	const std::vector<std::uint8_t>& bytes, const std::string& sourcePath)
{
	ModuleSections sections;
	if (!ParseModuleSectionsFromBytes(bytes, sections, nullptr)) return {};
	SymbolResolver resolver(sections.program, sections.resources, sourcePath, &sections.losable.removedDefinedItems);
	return resolver.NativeNames();
}

bool ReadDependencyPublicHeader(const std::string& sourcePath, const Dependency& dependency,
	std::string& outText, std::unordered_map<std::string, std::string>& structAliases, bool resourcesOnly)
{
	outText.clear();
	auto candidates = BuildModuleFileLookupCandidates(Utf8PathToPath(sourcePath), PathToUtf8(std::filesystem::path(dependency.path)));
	if (!dependency.resolvedPath.empty())
		candidates.push_back(Utf8PathToPath(dependency.resolvedPath));
	std::error_code ec;
	const auto path = std::find_if(candidates.begin(), candidates.end(), [&](const auto& candidate) {
		return std::filesystem::is_regular_file(candidate, ec);
	});
	if (path == candidates.end()) return false;
	const auto modulePath = PathToUtf8(*path);
	std::vector<std::uint8_t> bytes;
	ModuleSections sections;
	if (!ReadModuleBytesWithReadOptions(modulePath, {}, bytes, nullptr) ||
		!ParseModuleSectionsFromBytes(bytes, sections, nullptr)) return false;
	std::vector<EComDependencyRecord> dependencies;
	(void)ParseEComDependencies(sections.ecomSectionBytes, dependencies);
	SymbolResolver resolver(sections.program, sections.resources, modulePath, &sections.losable.removedDefinedItems);
	if (!resourcesOnly) outText = BuildPublicHeaderText(sections, modulePath, dependencies, {}, {}, resolver);
	// 宿主中的结构沿用原名，模块头文件与同名程序集消歧后使用别名。
	// 只从真实的公开声明建立映射，不从用户名称中的后缀猜测。
	for (const auto& item : sections.program.dataTypes) {
		if (!IsStructPublic(item) || IsStructHidden(item) || IsDependencyDefinedId(dependencies, item.header.dwId)) continue;
		const auto original = TrimAsciiCopy(item.name);
		const auto display = TrimAsciiCopy(resolver.ResolveUserName(item.header.dwId));
		if (!original.empty() && !display.empty() && original != display) structAliases.try_emplace(original, display);
	}
	// 公开资源也可作为常量引用，仅补充给检查器的内存接口，不改导出的模块头。
	for (const auto& item : sections.resources.constants) {
		if ((item.attr & 0x2) == 0 || IsConstantHidden(item) || IsDependencyDefinedId(dependencies, item.marker)) continue;
		if (item.pageType != kConstPageValue || item.valueText == "<图片>" || item.valueText == "<声音>")
			outText += "\r\n.常量 " + TrimAsciiCopy(resolver.ResolveUserName(item.marker)) + ", {}, 公开";
	}
	return true;
}

std::string ComputeLegacyBundleDigest(const ProjectBundle& bundle)
{
	return ComputeBundleDigestInternal(bundle, true, false);
}

std::string ComputeBundleDigest(const ProjectBundle& bundle)
{
	return ComputeBundleDigestInternal(bundle, true);
}

std::string ComputeBundleDigestWithoutSourceFiles(const ProjectBundle& bundle)
{
	return ComputeBundleDigestInternal(bundle, false);
}

bool Generator::GenerateDocument(
	const std::string& inputPath,
	Document& outDocument,
	std::string* outError,
	const ReadOptions& readOptions) const
{
	return GenerateDocumentInternal(inputPath, {}, readOptions, outDocument, outError);
}

bool Generator::GenerateBundleInternal(
	const std::string& inputPath,
	const GenerateOptions& options,
	const ReadOptions& readOptions,
	ProjectBundle& outBundle,
	std::string* outError) const
{
	runtime_logger::OperationStageTimer timer("generate_bundle", inputPath);
	if (outError != nullptr) {
		outError->clear();
	}

	std::vector<std::uint8_t> inputBytes;
	if (!ReadModuleBytesWithReadOptions(inputPath, readOptions, inputBytes, outError)) {
		return false;
	}
	timer.Record("read_decrypt");

	ModuleSections sections;
	if (!ParseModuleSectionsFromBytes(inputBytes, sections, outError)) {
		return false;
	}
	timer.Record("parse_sections");
	{
		SymbolResolver originalNames(sections.program, sections.resources, inputPath,
			&sections.losable.removedDefinedItems);
		for (auto& type : sections.program.dataTypes)
			type.originalName = originalNames.ResolveDeclarationName(type.name, type.comment, type.header.dwId);
	}
	if (options.includeImportedFunctions) {
		// 同一 EC 可嵌入多个同名上游类型。先按原生 ID 消歧，再统一解码声明与引用，
		// 不能在文本层合并名称，否则不同对象会绑定到同一份实现。
		// 匿名类型先确定统一名称，再按原生 ID 消歧，保证声明和所有引用一致。
		const auto anonymousAliases = BuildLocalAnonymousTypeAliasMap(sections);
		for (auto& type : sections.program.dataTypes) {
			if (!IsAnonymousPlaceholderTypeName(TrimAsciiCopy(type.name))) continue;
			if (const auto alias = anonymousAliases.find(type.header.dwId); alias != anonymousAliases.end())
				type.name = alias->second;
		}
		SymbolResolver names(sections.program, sections.resources, inputPath,
			&sections.losable.removedDefinedItems);
		std::unordered_set<std::string> occupied;
		const auto uniqueName = [&](std::string& name, const std::int32_t id) {
			std::string resolved = names.ResolveUserName(id);
			if (!occupied.insert(resolved).second) {
				resolved += "__native_" + std::to_string(static_cast<std::uint32_t>(id));
				while (!occupied.insert(resolved).second) resolved += "_";
			}
			name = std::move(resolved);
		};
		// 公开类型保留原名，隐藏副本使用稳定 ID 后缀。
		for (auto& page : sections.program.codePages)
			if (IsProgramPagePublic(sections, page.header.dwId)) uniqueName(page.name, page.header.dwId);
		for (auto& page : sections.program.codePages)
			if (!IsProgramPagePublic(sections, page.header.dwId)) uniqueName(page.name, page.header.dwId);
		for (auto& type : sections.program.dataTypes) uniqueName(type.name, type.header.dwId);
		occupied.clear();
		for (auto& item : sections.program.globals) uniqueName(item.name, item.marker);
		occupied.clear();
		for (auto& item : sections.program.dlls) uniqueName(item.name, item.header.dwId);
		occupied.clear();
		for (auto& item : sections.resources.constants) uniqueName(item.name, item.marker);
		occupied.clear();
		std::unordered_set<std::int32_t> ordinaryMethods;
		for (const auto& page : sections.program.codePages)
			if (page.baseClass == 0) ordinaryMethods.insert(page.functionIds.begin(), page.functionIds.end());
		for (auto& function : sections.program.functions)
			if (ordinaryMethods.contains(function.header.dwId) && (function.attr & 0x8) != 0)
				uniqueName(function.name, function.header.dwId);
		for (auto& function : sections.program.functions)
			if (ordinaryMethods.contains(function.header.dwId) && (function.attr & 0x8) == 0)
				uniqueName(function.name, function.header.dwId);
	}
	GenerateOptions effectiveOptions = options;
	effectiveOptions.supportLibrarySearchDirectories = readOptions.supportLibrarySearchDirectories;
	effectiveOptions.restrictSupportLibrarySearch = readOptions.restrictSupportLibrarySearch;
	if (!BuildBundleFromSections(sections, inputPath, effectiveOptions, outBundle, true)) {
		if (outError != nullptr && outError->empty()) {
			*outError = "build_bundle_failed";
		}
		return false;
	}
	outBundle.nativeSourceBytes = std::move(inputBytes);
	timer.Record("build_bundle");
	outBundle.nativeBundleDigest = ComputeBundleDigest(outBundle);
	timer.Record("digest");
	return true;
}

bool Generator::GenerateBundle(
	const std::string& inputPath,
	ProjectBundle& outBundle,
	std::string* outError,
	const ReadOptions& readOptions) const
{
	// EC 已内嵌上游实现，匿名类和隐藏函数也是可编辑源码的依赖闭包。
	// 与编译入口共用完整提取和名称消歧，避免普通拆包漏掉被引用的成员。
	GenerateOptions options;
	options.includeImportedFunctions = DetectSourceFileKindFromPath(inputPath) == SourceFileKind::EC;
	return GenerateBundleInternal(inputPath, options, readOptions, outBundle, outError);
}

bool Generator::GenerateCompilerBundle(
	const std::string& inputPath,
	ProjectBundle& outBundle,
	std::string* outError,
	const ReadOptions& readOptions) const
{
	GenerateOptions options;
	options.includeImportedFunctions = true;
	return GenerateBundleInternal(inputPath, options, readOptions, outBundle, outError);
}

bool ValidateNativeMethodBodyBytes(
	const std::vector<std::uint8_t>& expressionData,
	std::string* outError)
{
	if (outError != nullptr) {
		outError->clear();
	}
	if (expressionData.empty()) {
		return true;
	}

	std::unique_ptr<StatementBlock> block;
	return TryParseFunctionBody(expressionData, 0, block, outError);
}

bool TryMeasureNativeStatementEndOffset(
	const std::vector<std::uint8_t>& expressionData,
	size_t beginOffset,
	size_t& outEndOffset,
	std::string* outError)
{
	outEndOffset = beginOffset;
	if (outError != nullptr) {
		outError->clear();
	}
	if (beginOffset >= expressionData.size()) {
		if (outError != nullptr) {
			*outError = "statement_begin_offset_out_of_range";
		}
		return false;
	}

	ByteReader reader(expressionData);
	if (!reader.SetPosition(beginOffset)) {
		if (outError != nullptr) {
			*outError = "statement_begin_seek_failed";
		}
		return false;
	}

	std::uint8_t type = 0;
	if (!reader.ReadU8(type)) {
		if (outError != nullptr) {
			*outError = "statement_type_read_failed";
		}
		return false;
	}

	switch (type) {
	case 0x6A:
	case 0x6B:
	case 0x6C:
	case 0x6E:
	case 0x70:
	case 0x71:
		break;
	default:
		if (outError != nullptr) {
			std::ostringstream stream;
			stream << "statement_type_not_supported@0x" << std::hex << std::uppercase
				<< beginOffset << ":type=0x" << static_cast<int>(type);
			*outError = stream.str();
		}
		return false;
	}

	std::unique_ptr<Expr> callExpr;
	std::string ignoredCode;
	std::string ignoredComment;
	bool ignoredMask = false;
	std::string parseError;
	if (!ParseCallExpressionWithoutType(
			reader,
			callExpr,
			&ignoredCode,
			&ignoredComment,
			&ignoredMask,
			&parseError)) {
		if (outError != nullptr) {
			*outError = parseError.empty() ? "statement_call_parse_failed" : parseError;
		}
		return false;
	}

	if (type == 0x71) {
		const std::int32_t methodId = GetCallMethodId(callExpr);
		if (methodId != 4 && methodId != 6 && methodId != 8 && methodId != 10) {
			if (outError != nullptr) {
				*outError = "loop_tail_call_method_invalid";
			}
			return false;
		}
	}

	outEndOffset = reader.position();
	return true;
}

bool Generator::GenerateDocumentFromBytes(
	const std::vector<std::uint8_t>& inputBytes,
	const std::string& sourcePath,
	Document& outDocument,
	std::string* outError) const
{
	TraceLine(
		"GenerateDocumentFromBytes begin source=" + sourcePath +
		" bytes=" + std::to_string(inputBytes.size()));
	if (outError != nullptr) {
		outError->clear();
	}

	ModuleSections sections;
	if (!ParseModuleSectionsFromBytes(inputBytes, sections, outError)) {
		TraceLine("GenerateDocumentFromBytes parse_failed");
		return false;
	}
	TraceLine(
		"GenerateDocumentFromBytes parsed code_pages=" + std::to_string(sections.program.codePages.size()) +
		" functions=" + std::to_string(sections.program.functions.size()) +
		" globals=" + std::to_string(sections.program.globals.size()) +
		" data_types=" + std::to_string(sections.program.dataTypes.size()) +
		" dlls=" + std::to_string(sections.program.dlls.size()) +
		" forms=" + std::to_string(sections.resources.forms.size()) +
		" constants=" + std::to_string(sections.resources.constants.size()));

	if (!BuildDocumentFromSections(sections, sourcePath, {}, outDocument)) {
		if (outError != nullptr && outError->empty()) {
			*outError = "build_document_failed";
		}
		TraceLine("GenerateDocumentFromBytes build_document_failed");
		return false;
	}
	TraceLine("GenerateDocumentFromBytes pages_done count=" + std::to_string(outDocument.pages.size()));
	TraceLine("GenerateDocumentFromBytes end");
	return true;
}

bool Generator::GenerateBundleFromBytes(
	const std::vector<std::uint8_t>& inputBytes,
	const std::string& sourcePath,
	ProjectBundle& outBundle,
	std::string* outError,
	const ProjectBundle* workspace) const
{
	if (outError != nullptr) {
		outError->clear();
	}

	ModuleSections sections;
	if (!ParseModuleSectionsFromBytes(inputBytes, sections, outError)) {
		return false;
	}
	GenerateOptions options;
	// 模块目录包含全部内嵌页，其内部编号一直由回包重新分配，不在此列。
	if (workspace != nullptr && workspace->sourceFileKind != SourceFileKind::EC) {
		for (const auto& page : workspace->nativeSourceSnapshots) {
			options.requiredIds.insert(page.classId);
			for (const auto& method : page.methods) options.requiredIds.insert(method.id);
		}
	}
	if (!BuildBundleFromSections(sections, sourcePath, options, outBundle, false)) {
		if (outError != nullptr && outError->empty()) {
			*outError = "build_bundle_failed";
		}
		return false;
	}
	outBundle.nativeSourceBytes = inputBytes;
	outBundle.nativeBundleDigest = ComputeBundleDigest(outBundle);
	return true;
}

bool Generator::GenerateDocumentInternal(
	const std::string& inputPath,
	const GenerateOptions& options,
	const ReadOptions& readOptions,
	Document& outDocument,
	std::string* outError) const
{
	TraceLine("GenerateDocumentInternal begin input=" + inputPath);
	if (outError != nullptr) {
		outError->clear();
	}

	std::vector<std::uint8_t> inputBytes;
	if (!ReadModuleBytesWithReadOptions(inputPath, readOptions, inputBytes, outError)) {
		TraceLine("GenerateDocumentInternal read_or_decrypt_failed");
		return false;
	}

	ModuleSections sections;
	if (!ParseModuleSectionsFromBytes(inputBytes, sections, outError)) {
		TraceLine("GenerateDocumentInternal parse_failed");
		return false;
	}
	TraceLine(
		"GenerateDocumentInternal parsed code_pages=" + std::to_string(sections.program.codePages.size()) +
		" functions=" + std::to_string(sections.program.functions.size()) +
		" globals=" + std::to_string(sections.program.globals.size()) +
		" data_types=" + std::to_string(sections.program.dataTypes.size()) +
		" dlls=" + std::to_string(sections.program.dlls.size()) +
		" forms=" + std::to_string(sections.resources.forms.size()) +
		" constants=" + std::to_string(sections.resources.constants.size()));

	GenerateOptions effectiveOptions = options;
	effectiveOptions.supportLibrarySearchDirectories = readOptions.supportLibrarySearchDirectories;
	effectiveOptions.restrictSupportLibrarySearch = readOptions.restrictSupportLibrarySearch;
	if (!BuildDocumentFromSections(sections, inputPath, effectiveOptions, outDocument)) {
		if (outError != nullptr && outError->empty()) {
			*outError = "build_document_failed";
		}
		TraceLine("GenerateDocumentInternal build_document_failed");
		return false;
	}
	TraceLine("GenerateDocumentInternal pages_done count=" + std::to_string(outDocument.pages.size()));
	TraceLine("GenerateDocumentInternal end");
	return true;
}

bool Generator::GenerateText(const Document& document, std::string& outText, std::string* outError) const
{
	if (outError != nullptr) {
		outError->clear();
	}

	std::ostringstream stream;
	stream << "e2txt Generated Dump\r\n";
	stream << "source=" << document.sourcePath << "\r\n";
	if (!document.outputPath.empty()) {
		stream << "output=" << document.outputPath << "\r\n";
	}
	stream << "project=" << document.projectName << "\r\n";
	stream << "version=" << document.versionText << "\r\n";
	stream << "total_pages=" << document.pages.size() << "\r\n";

	if (!document.dependencies.empty()) {
		stream << "\r\n";
		stream << "================================================================================\r\n";
		stream << "[Dependencies]\r\n";
		stream << "--------------------------------------------------------------------------------\r\n";
		for (const auto& item : document.dependencies) {
			if (item.kind == DependencyKind::ELib) {
				stream << "ELib name=" << item.name
					<< " file=" << item.fileName
					<< " guid=" << item.guid
					<< " version=" << item.versionText << "\r\n";
			}
			else {
				stream << "ECom name=" << item.name
					<< " path=" << item.path
					<< " re_export=" << (item.reExport ? "true" : "false") << "\r\n";
			}
		}
	}

	for (size_t i = 0; i < document.pages.size(); ++i) {
		const auto& page = document.pages[i];
		stream << "\r\n";
		stream << "================================================================================\r\n";
		stream << "[" << (i + 1) << "/" << document.pages.size() << "] type=" << page.typeName << " name=" << page.name << "\r\n";
		stream << "--------------------------------------------------------------------------------\r\n";
		for (const auto& line : page.lines) {
			stream << line << "\r\n";
		}
	}

	for (const auto& formXml : document.formXmls) {
		stream << "\r\n";
		stream << "================================================================================\r\n";
		stream << "[Form XML] " << formXml.name << "\r\n";
		stream << "--------------------------------------------------------------------------------\r\n";
		for (const auto& line : formXml.lines) {
			stream << line << "\r\n";
		}
	}

	outText = stream.str();
	return true;
}

bool Generator::GenerateToFile(
	const std::string& inputPath,
	const std::string& outputPath,
	std::string* outSummary,
	std::string* outError,
	const GenerateOptions& options) const
{
	TraceLine("GenerateToFile begin");
	if (outError != nullptr) {
		outError->clear();
	}
	if (outSummary != nullptr) {
		outSummary->clear();
	}

	Document document;
	if (!GenerateDocumentInternal(inputPath, options, {}, document, outError)) {
		TraceLine("GenerateToFile generate_document_failed");
		return false;
	}

	document.outputPath = outputPath;
	std::string text;
	if (!GenerateText(document, text, outError)) {
		TraceLine("GenerateToFile generate_text_failed");
		return false;
	}

	std::ofstream out(Utf8PathToPath(outputPath), std::ios::binary);
	if (!out.is_open()) {
		if (outError != nullptr) {
			*outError = "open_output_file_failed";
		}
		TraceLine("GenerateToFile open_output_failed");
		return false;
	}
	out.write(text.data(), static_cast<std::streamsize>(text.size()));
	out.close();
	TraceLine("GenerateToFile write_done");

	if (outSummary != nullptr) {
		*outSummary = "pages=" + std::to_string(document.pages.size()) + ", output=" + outputPath;
	}
	return true;
}

}  // namespace e2txt
