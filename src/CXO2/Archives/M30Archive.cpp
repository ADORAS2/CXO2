#include <CXO2/Archives/M30Archive.hpp>
#include <Genode/IO/BufferedInputStream.hpp>
#include <Genode/Utilities/StringHelper.hpp>
#include <cstring>

namespace Cx
{
    bool M30Archive::LoadFromFile(const std::filesystem::path& fileName)
    {
        if (!Archive::LoadFromFile(Gx::LocalFileSystem::Instance().GetFullName(fileName)))
            return false;

        if (!m_fileStream.open(Gx::LocalFileSystem::Instance().GetFullName(fileName)))
            return false;

        if (!m_fileStream.seek(0).has_value())
            return false;

        if (!ReadStream(&m_header, sizeof(m_header)))
            return false;

        if (const auto signature = std::string(m_header.Signature, 3); signature != "M30")
            return false;

        const auto entries = GetFileEntries();
        return !entries.empty();
    }

    Gx::ResourcePtr<sf::InputStream> M30Archive::Open(const std::filesystem::path& fileName) const
    {
        const auto header = GetFileInfo(fileName);
        if (!header)
            throw Gx::ResourceAccessException(fileName.string(), "The specified name is not found for this archive");

        if (header->GetSize() == 0)
            return nullptr;

        auto data = std::vector<std::byte>(header->GetSize());
        if (!ReadFile(dynamic_cast<FileInfo&>(*header), data.data(), data.size()).has_value())
            return nullptr;

        std::unique_ptr<sf::InputStream> stream = std::make_unique<Gx::BufferedInputStream>(std::move(data));
        return stream;
    }

    Gx::ResourcePtr<sf::InputStream> M30Archive::Open(const unsigned int index) const
    {
        const auto iterator = m_entries.find(index);
        if (iterator == m_entries.end())
            throw Gx::ResourceAccessException(std::to_string(index), "The specified index is out of bounds for this archive");

        const auto header = &iterator->second;
        if (header->GetSize() == 0)
            return nullptr;

        auto data = std::vector<std::byte>(header->GetSize());
        if (!ReadFile(*header, data.data(), data.size()).has_value())
            return nullptr;

        std::unique_ptr<sf::InputStream> stream = std::make_unique<Gx::BufferedInputStream>(std::move(data));
        return stream;
    }

    std::unique_ptr<Gx::FileInfo> M30Archive::GetFileInfo(const std::filesystem::path& fileName) const
    {
        const auto name = fileName.string();
        if (Gx::StringHelper::StartsWith(name, Gx::StringHelper::Split(GetPrefix(), '/').front()) && name.find(':') != std::string::npos)
        {
            const auto tokens = Gx::StringHelper::Split(name, ':');
            if (tokens.size() != 2)
                return nullptr;

            if (const auto it = m_entries.find(std::stoi(tokens[1])); it != m_entries.end() && it->second.GetSize() > 0)
                return std::make_unique<FileInfo>(it->second);

            return nullptr;
        }

        for (auto const& [key, header] : m_entries)
        {
            if (header.GetName() == name && header.GetSize() > 0)
                return std::make_unique<FileInfo>(header);
        }

        return nullptr;
    }

    std::optional<std::size_t> M30Archive::ReadFile(const unsigned int index, void* data, const std::size_t size) const
    {
        const auto iterator = m_entries.find(index);
        if (iterator == m_entries.end())
            throw Gx::ResourceAccessException(std::to_string(index), "The specified index is out of bounds for this archive");

        return ReadFile(iterator->second, data, size);
    }

    std::optional<std::size_t> M30Archive::ReadFile(const std::filesystem::path& fileName, void* data, const std::size_t size) const
    {
        const auto header = GetFileInfo(fileName);
        if (!header)
            throw Gx::ResourceAccessException(fileName.string(), "The specified name is not found for this archive");

        return ReadFile(dynamic_cast<FileInfo&>(*header), data, size);
    }

    bool M30Archive::Contains(const std::filesystem::path& name) const
    {
        return GetFileInfo(name) != nullptr;
    }

    std::optional<std::size_t> M30Archive::GetFileSize(const std::filesystem::path& fileName) const
    {
        const auto header = GetFileInfo(fileName);
        if (!header)
            throw Gx::ResourceAccessException(fileName.string(), "The specified name is not found for this archive");

        return header->GetSize();
    }

    std::vector<std::unique_ptr<Gx::FileInfo>> M30Archive::GetFileEntries() const
    {
        std::vector<std::unique_ptr<Gx::FileInfo>> result;

        m_entries.clear();
        const auto fileSizeOpt = m_fileStream.getSize();
        const std::int64_t fileSize = fileSizeOpt.value_or(0);

        if (m_header.SampleOffset >= fileSize || !m_fileStream.seek(m_header.SampleOffset).has_value())
            return result;

        for (unsigned int i = 0; i < m_header.SampleCount; i++)
        {
            const auto offset = m_fileStream.tell();
            if (!offset.has_value() || offset.value() + static_cast<std::int64_t>(sizeof(M30SampleHeader)) > fileSize)
                break;

            auto sampleHeader = M30SampleHeader();
            if (!ReadStream(&sampleHeader, sizeof(sampleHeader)))
                break;

            const auto dataPos = m_fileStream.tell();
            if (!dataPos.has_value() || dataPos.value() + static_cast<std::int64_t>(sampleHeader.Size) > fileSize)
                break;

            if (!m_fileStream.seek(dataPos.value() + static_cast<std::int64_t>(sampleHeader.Size)).has_value())
                break;

            if (sampleHeader.Size == 0)
                continue;

            // Null-terminated ASCII/CP949 안전 추출 (비ASCII 바이트로 인한 인코딩 예외 방지)
            std::size_t nameLen = 0;
            while (nameLen < sizeof(sampleHeader.Name) && sampleHeader.Name[nameLen] != '\0')
                ++nameLen;

            std::string safeName(sampleHeader.Name, nameLen);
            while (!safeName.empty() && (safeName.back() == ' ' || safeName.back() == '\r' || safeName.back() == '\n'))
                safeName.pop_back();

            unsigned int reference = sampleHeader.Reference + (sampleHeader.CodecCode == 0 ? 1000 : 0);
            auto entry = FileInfo(
                *this,
                safeName,
                sampleHeader.Size,
                reference,
                offset.value()
            );

            m_entries[reference] = entry;
            result.push_back(std::make_unique<FileInfo>(entry));
        }

        return result;
    }

    bool M30Archive::ReadStream(void* data, const std::uint64_t size) const
    {
        return m_fileStream.read(data, static_cast<std::int64_t>(size)) == size;
    }

    std::optional<std::size_t> M30Archive::ReadFile(const FileInfo& entry, void* data, std::size_t size) const
    {
        if (entry.GetSize() == 0 || data == nullptr || size == 0)
            return 0;

        auto sampleHeader = M30SampleHeader();
        if (!m_fileStream.seek(static_cast<std::int64_t>(entry.GetOffset())).has_value())
            return std::nullopt;

        if (!ReadStream(&sampleHeader, sizeof(sampleHeader)))
            return std::nullopt;

        if (sampleHeader.Size == 0)
            return 0;

        auto sampleData = std::vector<std::uint8_t>(sampleHeader.Size);
        const auto read = m_fileStream.read(sampleData.data(), sampleHeader.Size);

        if (!read.has_value() || read.value() <= 0)
            return read;

        const auto validBytes = static_cast<std::size_t>(read.value());
        if (size > validBytes)
            size = validBytes;

        DecodeSample(sampleData, m_header.EncodingCode);
        std::memcpy(data, sampleData.data(), size);

        return read;
    }

    void M30Archive::DecodeSample(std::vector<std::uint8_t>& data, const int encodingCode)
    {
        if (data.size() < 4)
            return;

        // 이미 비암호화 평문 오디오(RIFF WAV 또는 OggS)인 경우 복호화 건너뛰기
        if (std::memcmp(data.data(), "RIFF", 4) == 0 || std::memcmp(data.data(), "OggS", 4) == 0)
            return;

        if (encodingCode == 16) // nami
        {
            for (std::size_t i = 0; i + 3 < data.size(); i += 4)
            {
                data[i + 0] = 'n' ^ data[i + 0];
                data[i + 1] = 'a' ^ data[i + 1];
                data[i + 2] = 'm' ^ data[i + 2];
                data[i + 3] = 'i' ^ data[i + 3];
            }
        }
        else if (encodingCode == 1) // 0412
        {
            for (std::size_t i = 0; i + 3 < data.size(); i += 4)
            {
                data[i + 0] = '0' ^ data[i + 0];
                data[i + 1] = '4' ^ data[i + 1];
                data[i + 2] = '1' ^ data[i + 2];
                data[i + 3] = '2' ^ data[i + 3];
            }
        }
    }
}
