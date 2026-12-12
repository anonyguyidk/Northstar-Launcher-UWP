#include "steam_protobuf.h"

#include <cstring>

namespace NS::Steam::Protobuf
{
	namespace
	{
		void AppendVarint(std::vector<std::uint8_t>& output, std::uint64_t value)
		{
			while (value >= 0x80U)
			{
				output.push_back(static_cast<std::uint8_t>((value & 0x7fU) | 0x80U));
				value >>= 7U;
			}
			output.push_back(static_cast<std::uint8_t>(value));
		}

		void AppendKey(std::vector<std::uint8_t>& output, std::uint32_t field, WireType wireType)
		{
			AppendVarint(output, (static_cast<std::uint64_t>(field) << 3U) | static_cast<std::uint64_t>(wireType));
		}

		void AppendFixed32(std::vector<std::uint8_t>& output, std::uint32_t value)
		{
			for (int index = 0; index < 4; ++index)
				output.push_back(static_cast<std::uint8_t>((value >> (index * 8)) & 0xffU));
		}

		void AppendFixed64(std::vector<std::uint8_t>& output, std::uint64_t value)
		{
			for (int index = 0; index < 8; ++index)
				output.push_back(static_cast<std::uint8_t>((value >> (index * 8)) & 0xffU));
		}
	} // namespace

	void Writer::WriteVarint(std::uint32_t field, std::uint64_t value)
	{
		AppendKey(output_, field, WireType::Varint);
		AppendVarint(output_, value);
	}

	void Writer::WriteFixed32(std::uint32_t field, std::uint32_t value)
	{
		AppendKey(output_, field, WireType::Fixed32);
		AppendFixed32(output_, value);
	}

	void Writer::WriteFixed64(std::uint32_t field, std::uint64_t value)
	{
		AppendKey(output_, field, WireType::Fixed64);
		AppendFixed64(output_, value);
	}

	void Writer::WriteBytes(std::uint32_t field, const std::uint8_t* data, std::size_t size)
	{
		AppendKey(output_, field, WireType::LengthDelimited);
		AppendVarint(output_, size);
		if (size > 0 && data != nullptr)
			output_.insert(output_.end(), data, data + size);
	}

	void Writer::WriteString(std::uint32_t field, std::string_view value)
	{
		WriteBytes(field, reinterpret_cast<const std::uint8_t*>(value.data()), value.size());
	}

	void Writer::WriteMessage(std::uint32_t field, const std::vector<std::uint8_t>& value)
	{
		WriteBytes(field, value.empty() ? nullptr : value.data(), value.size());
	}

	bool Reader::ReadVarint(std::uint64_t& value)
	{
		std::uint64_t result = 0;
		unsigned int shift = 0;
		while (position_ < size_)
		{
			const std::uint8_t byte = data_[position_++];
			if (shift >= 64U)
				return false;
			result |= static_cast<std::uint64_t>(byte & 0x7fU) << shift;
			if ((byte & 0x80U) == 0)
			{
				value = result;
				return true;
			}
			shift += 7U;
		}
		return false;
	}

	bool Reader::ReadFixed32(std::uint32_t& value)
	{
		if (size_ - position_ < 4U)
			return false;
		std::uint32_t result = 0;
		for (int index = 0; index < 4; ++index)
			result |= static_cast<std::uint32_t>(data_[position_ + static_cast<std::size_t>(index)]) << (index * 8);
		position_ += 4U;
		value = result;
		return true;
	}

	bool Reader::ReadFixed64(std::uint64_t& value)
	{
		if (size_ - position_ < 8U)
			return false;
		std::uint64_t result = 0;
		for (int index = 0; index < 8; ++index)
			result |= static_cast<std::uint64_t>(data_[position_ + static_cast<std::size_t>(index)]) << (index * 8);
		position_ += 8U;
		value = result;
		return true;
	}

	bool Reader::ReadRawBytes(std::size_t count, std::vector<std::uint8_t>& value)
	{
		if (count > size_ - position_)
			return false;
		value.assign(data_ + position_, data_ + position_ + count);
		position_ += count;
		return true;
	}

	bool Reader::ReadBytes(std::vector<std::uint8_t>& value)
	{
		std::uint64_t length = 0;
		if (!ReadVarint(length))
			return false;
		if (length > size_ - position_)
			return false;
		return ReadRawBytes(static_cast<std::size_t>(length), value);
	}

	bool Reader::ReadString(std::string& value)
	{
		std::vector<std::uint8_t> bytes;
		if (!ReadBytes(bytes))
			return false;
		value.assign(bytes.begin(), bytes.end());
		return true;
	}

	bool Reader::ReadField(std::uint32_t& field, WireType& wireType)
	{
		if (AtEnd())
			return false;
		std::uint64_t key = 0;
		if (!ReadVarint(key))
			return false;
		field = static_cast<std::uint32_t>(key >> 3U);
		const auto type = static_cast<std::uint32_t>(key & 0x7U);
		if (type > static_cast<std::uint32_t>(WireType::Fixed32))
			return false;
		wireType = static_cast<WireType>(type);
		return true;
	}

	bool Reader::SkipField(WireType wireType)
	{
		switch (wireType)
		{
		case WireType::Varint:
		{
			std::uint64_t ignored = 0;
			return ReadVarint(ignored);
		}
		case WireType::Fixed64:
		{
			std::uint64_t ignored = 0;
			return ReadFixed64(ignored);
		}
		case WireType::LengthDelimited:
		{
			std::vector<std::uint8_t> ignored;
			return ReadBytes(ignored);
		}
		case WireType::Fixed32:
		{
			std::uint32_t ignored = 0;
			return ReadFixed32(ignored);
		}
		case WireType::StartGroup:
		case WireType::EndGroup:
		default:
			return false;
		}
	}
} // namespace NS::Steam::Protobuf
