#pragma once

// Minimal protobuf wire-format reader/writer used by the Steam transport.
// Only the subset required by Steam's CM and depot manifest messages is
// implemented: varint, fixed32, fixed64 and length-delimited fields.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace NS::Steam::Protobuf
{
	enum class WireType : std::uint32_t
	{
		Varint = 0,
		Fixed64 = 1,
		LengthDelimited = 2,
		StartGroup = 3,
		EndGroup = 4,
		Fixed32 = 5,
	};

	class Writer
	{
	public:
		explicit Writer(std::vector<std::uint8_t>& output)
			: output_(output)
		{
		}

		void WriteVarint(std::uint32_t field, std::uint64_t value);
		void WriteFixed32(std::uint32_t field, std::uint32_t value);
		void WriteFixed64(std::uint32_t field, std::uint64_t value);
		void WriteBytes(std::uint32_t field, const std::uint8_t* data, std::size_t size);
		void WriteString(std::uint32_t field, std::string_view value);
		void WriteMessage(std::uint32_t field, const std::vector<std::uint8_t>& value);

		const std::vector<std::uint8_t>& Data() const { return output_; }
		std::vector<std::uint8_t> Take() { return std::move(output_); }

	private:
		std::vector<std::uint8_t>& output_;
	};

	class Reader
	{
	public:
		Reader(const std::uint8_t* data, std::size_t size)
			: data_(data)
			, size_(size)
		{
		}

		bool AtEnd() const { return position_ >= size_; }
		std::size_t Position() const { return position_; }
		std::size_t Size() const { return size_; }
		bool ReadVarint(std::uint64_t& value);
		bool ReadFixed32(std::uint32_t& value);
		bool ReadFixed64(std::uint64_t& value);
		bool ReadBytes(std::vector<std::uint8_t>& value);
		bool ReadString(std::string& value);
		// Reads the next field header. Returns false at end of buffer or on error.
		bool ReadField(std::uint32_t& field, WireType& wireType);
		bool SkipField(WireType wireType);

	private:
		bool ReadRawBytes(std::size_t count, std::vector<std::uint8_t>& value);

		const std::uint8_t* data_ = nullptr;
		std::size_t size_ = 0;
		std::size_t position_ = 0;
	};
} // namespace NS::Steam::Protobuf
