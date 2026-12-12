// Parsers for the PICS product info and content server directory payloads.

#include "steam_cm_client.h"
#include "steam_protobuf.h"

#include <cstring>

namespace NS::Steam
{
	namespace
	{
		// CMsgClientPICSProductInfoResponse:
		//   1 = packages, 2 = apps, 3 = unknown packages, 4 = unknown apps,
		//   5 = response_pending.
		// CMsgClientPICSAppInfo:
		//   1 = appid, 2 = change number, 3 = missing token, 4 = pic,
		//   5 = sha, 6 = buffer, 7 = size.
		//
		// The app info "buffer" is a nested ContentManifestPayload-like
		// structure. Depot information is carried in the app's VDF blob, which
		// SteamKit exposes via CMsgClientPICSProductInfoResponse field 2 ->
		// CMsgClientPICSAppInfo -> buffer.
		//
		// The depot list is encoded in the app's binary VDF "depots" section.
		// Rather than embedding a full VDF parser we extract the depot ids,
		// names and manifest ids from the known key layout using a small
		// recursive scanner.
		struct VdfEntry
		{
			std::string key;
			std::string value;
			std::vector<VdfEntry> children;
		};

		// Minimal binary VDF (KeyValues) parser. Steam app info blobs use the
		// binary keyvalue format with type markers.
		bool ParseBinaryVdf(const std::uint8_t* data, std::size_t size, std::size_t& offset, VdfEntry& entry, int depth)
		{
			if (depth > 16)
				return false;

			auto readCString = [&](std::string& out) -> bool {
				out.clear();
				while (offset < size)
				{
					const std::uint8_t character = data[offset++];
					if (character == 0)
						return true;
					out.push_back(static_cast<char>(character));
				}
				return false;
			};

			std::string type;
			if (!readCString(type))
				return false;
			if (type.empty())
				return false;

			if (type == "none")
			{
				entry.key.clear();
				entry.value.clear();
				return true;
			}

			if (!readCString(entry.key))
				return false;

			if (type == "string")
			{
				if (!readCString(entry.value))
					return false;
				return true;
			}

			if (type == "int32")
			{
				if (offset + 4 > size)
					return false;
				const std::uint32_t value = static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
											(static_cast<std::uint32_t>(data[offset + 2]) << 16U) |
											(static_cast<std::uint32_t>(data[offset + 3]) << 24U);
				offset += 4;
				entry.value = std::to_string(value);
				return true;
			}

			if (type == "uint64")
			{
				if (offset + 8 > size)
					return false;
				std::uint64_t value = 0;
				for (int index = 0; index < 8; ++index)
					value |= static_cast<std::uint64_t>(data[offset + static_cast<std::size_t>(index)]) << (index * 8);
				offset += 8;
				entry.value = std::to_string(value);
				return true;
			}

			if (type == "float32")
			{
				if (offset + 4 > size)
					return false;
				offset += 4;
				entry.value = "0";
				return true;
			}

			if (type == "color")
			{
				if (offset + 4 > size)
					return false;
				offset += 4;
				entry.value = "0";
				return true;
			}

			if (type == "pointer")
			{
				if (offset + 4 > size)
					return false;
				offset += 4;
				entry.value = "0";
				return true;
			}

			if (type == "wstring")
			{
				if (offset + 2 > size)
					return false;
				const std::uint16_t length = static_cast<std::uint16_t>(data[offset] | (data[offset + 1] << 8U));
				offset += 2;
				if (offset + length > size)
					return false;
				entry.value.assign(reinterpret_cast<const char*>(data + offset), length);
				offset += length;
				return true;
			}

			if (type == "array" || type == "nested")
			{
				entry.value.clear();
				while (true)
				{
					if (offset >= size)
						return false;
					if (data[offset] == 0x08)
					{
						// End of the nested block.
						++offset;
						return true;
					}
					VdfEntry child;
					if (!ParseBinaryVdf(data, size, offset, child, depth + 1))
						return false;
					entry.children.push_back(std::move(child));
				}
			}

			return false;
		}

		const VdfEntry* FindChild(const VdfEntry& entry, const std::string& key)
		{
			for (const VdfEntry& child : entry.children)
			{
				if (child.key == key)
					return &child;
			}
			return nullptr;
		}

		std::string ChildValue(const VdfEntry& entry, const std::string& key)
		{
			const VdfEntry* child = FindChild(entry, key);
			return child ? child->value : std::string();
		}

		std::uint64_t ChildUInt(const VdfEntry& entry, const std::string& key)
		{
			const std::string value = ChildValue(entry, key);
			if (value.empty())
				return 0;
			try
			{
				return std::stoull(value);
			}
			catch (...)
			{
				return 0;
			}
		}

		void ExtractDepots(const VdfEntry& appInfo, ProductInfo& productInfo)
		{
			// The app info blob nests "config"/"depots" depending on the
			// Steam version; search recursively for a "depots" node.
			const VdfEntry* depots = FindChild(appInfo, "depots");
			if (!depots)
			{
				for (const VdfEntry& child : appInfo.children)
				{
					const VdfEntry* nested = FindChild(child, "depots");
					if (nested)
					{
						depots = nested;
						break;
					}
				}
			}
			if (!depots)
				return;

			for (const VdfEntry& child : depots->children)
			{
				// Depot ids are numeric keys.
				if (child.key.empty() || child.key[0] < '0' || child.key[0] > '9')
					continue;

				DepotInfo depot;
				depot.depotId = static_cast<std::uint32_t>(std::strtoul(child.key.c_str(), nullptr, 10));
				depot.maxSize = static_cast<std::uint32_t>(ChildUInt(child, "maxsize"));
				depot.name = ChildValue(child, "name");
				depot.osList = ChildValue(child, "oslist");

				// The manifest id lives under "manifests" -> "<id>" -> "gid".
				if (const VdfEntry* manifests = FindChild(child, "manifests"))
				{
					for (const VdfEntry& manifest : manifests->children)
					{
						depot.manifestId = ChildUInt(manifest, "gid");
						if (depot.manifestId != 0)
							break;
					}
				}
				productInfo.depots.push_back(std::move(depot));
			}
		}
	} // namespace

	void SteamCmClient::ParseAppInfo(const std::vector<std::uint8_t>& data, ProductInfo& productInfo)
	{
		Protobuf::Reader reader(data.data(), data.size());
		std::uint32_t field = 0;
		Protobuf::WireType wireType = Protobuf::WireType::Varint;
		std::uint32_t appId = 0;
		std::string appName;
		std::vector<std::uint8_t> buffer;
		std::vector<std::uint8_t> vdf;

		while (reader.ReadField(field, wireType))
		{
			switch (field)
			{
			case 1:
				if (wireType == Protobuf::WireType::Varint)
				{
					std::uint64_t value = 0;
					reader.ReadVarint(value);
					appId = static_cast<std::uint32_t>(value);
				}
				else if (!reader.SkipField(wireType))
					return;
				break;
			case 4:
				// pic (length prefixed string)
				if (wireType == Protobuf::WireType::LengthDelimited)
				{
					std::string pic;
					if (!reader.ReadString(pic))
						return;
					appName = pic;
				}
				else if (!reader.SkipField(wireType))
					return;
				break;
			case 6:
				if (wireType == Protobuf::WireType::LengthDelimited)
				{
					if (!reader.ReadBytes(buffer))
						return;
				}
				else if (!reader.SkipField(wireType))
					return;
				break;
			case 8:
				// v2 (the newer app info blob)
				if (wireType == Protobuf::WireType::LengthDelimited)
				{
					if (!reader.ReadBytes(vdf))
						return;
				}
				else if (!reader.SkipField(wireType))
					return;
				break;
			default:
				if (!reader.SkipField(wireType))
					return;
				break;
			}
		}

		if (appId != 0)
			productInfo.appId = appId;
		if (!appName.empty())
			productInfo.name = std::move(appName);

		// The v2 blob is a binary keyvalues document.
		if (!vdf.empty())
		{
			std::size_t offset = 0;
			VdfEntry root;
			if (ParseBinaryVdf(vdf.data(), vdf.size(), offset, root, 0))
				ExtractDepots(root, productInfo);
		}
	}

	bool SteamCmClient::ParseCdnServer(const std::vector<std::uint8_t>& data, CdnServer& server)
	{
		// CContentServerDirectory_Server:
		//   1 = type, 2 = host, 3 = vhost, 4 = load, 5 = weighted_load,
		//   6 = cell_id, 7 = https_support, 8 = num_entries_in_client_list.
		Protobuf::Reader reader(data.data(), data.size());
		std::uint32_t field = 0;
		Protobuf::WireType wireType = Protobuf::WireType::Varint;
		while (reader.ReadField(field, wireType))
		{
			switch (field)
			{
			case 1:
				if (wireType == Protobuf::WireType::LengthDelimited)
				{
					std::string type;
					if (!reader.ReadString(type))
						return false;
					server.type = std::move(type);
				}
				else if (!reader.SkipField(wireType))
					return false;
				break;
			case 2:
				if (wireType == Protobuf::WireType::LengthDelimited)
				{
					std::string host;
					if (!reader.ReadString(host))
						return false;
					server.host = std::move(host);
				}
				else if (!reader.SkipField(wireType))
					return false;
				break;
			case 3:
				if (wireType == Protobuf::WireType::LengthDelimited)
				{
					std::string vhost;
					if (!reader.ReadString(vhost))
						return false;
					server.vhost = std::move(vhost);
				}
				else if (!reader.SkipField(wireType))
					return false;
				break;
			case 4:
				if (wireType == Protobuf::WireType::Varint)
				{
					std::uint64_t value = 0;
					reader.ReadVarint(value);
					server.load = static_cast<std::uint32_t>(value);
				}
				else if (!reader.SkipField(wireType))
					return false;
				break;
			case 5:
				if (wireType == Protobuf::WireType::Varint)
				{
					std::uint64_t value = 0;
					reader.ReadVarint(value);
					server.weightedLoad = static_cast<std::uint32_t>(value);
				}
				else if (!reader.SkipField(wireType))
					return false;
				break;
			case 6:
				if (wireType == Protobuf::WireType::Varint)
				{
					std::uint64_t value = 0;
					reader.ReadVarint(value);
					server.cellId = static_cast<std::uint32_t>(value);
				}
				else if (!reader.SkipField(wireType))
					return false;
				break;
			case 7:
				if (wireType == Protobuf::WireType::LengthDelimited)
				{
					std::string support;
					if (!reader.ReadString(support))
						return false;
					server.httpsSupport = (support != "none" && support != "optional");
				}
				else if (!reader.SkipField(wireType))
					return false;
				break;
			default:
				if (!reader.SkipField(wireType))
					return false;
				break;
			}
		}

		if (server.host.empty() && server.vhost.empty())
			return false;
		if (server.vhost.empty())
			server.vhost = server.host;
		return true;
	}

} // namespace NS::Steam
