/*
 *  device_state_codec.h - Self-contained canonical fixed-width LE binary codec
 *  for SheepStation / NewWorld machine & device state serialization.
 *
 *  Header-only by design: standalone machine unit tests compile individual
 *  dev_*.cpp files without linking vm_snapshot.o or external libraries.
 *
 *  Wire format rules:
 *    - Explicit little-endian byte order for all multi-byte integers.
 *    - Booleans encoded strictly as 0x00 or 0x01; decoding rejects values > 1.
 *    - No host pointers, no sizeof(T) struct memcpys, no platform padding.
 *    - Tagged nested sub-blocks:
 *        [u32 tag (FourCC LE)][u16 version][u16 flags][u32 payload_size]
 *        followed by `payload_size` bytes.
 *    - Readers are strictly bounds-checked and fail closed on truncation,
 *      overflow, tag/version mismatch, or unconsumed trailing bytes.
 */

#ifndef DEVICE_STATE_CODEC_H
#define DEVICE_STATE_CODEC_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

static inline uint32_t DeviceStateTag(char a, char b, char c, char d)
{
	return (uint32_t)(uint8_t)a |
	       ((uint32_t)(uint8_t)b << 8) |
	       ((uint32_t)(uint8_t)c << 16) |
	       ((uint32_t)(uint8_t)d << 24);
}

static const size_t DEVICE_STATE_BLOCK_HEADER_SIZE = 12u;

class DeviceStateWriter {
public:
	DeviceStateWriter() : ok_(true) {}

	void Clear()
	{
		buf_.clear();
		block_stack_.clear();
		ok_ = true;
	}

	bool Ok() const { return ok_; }
	bool Finalized() const { return ok_ && block_stack_.empty(); }

	const std::vector<uint8_t> &Data() const { return buf_; }
	const uint8_t *Bytes() const { return buf_.empty() ? NULL : &buf_[0]; }
	size_t Size() const { return buf_.size(); }

	bool WriteU8(uint8_t v)
	{
		if (!ok_)
			return false;
		buf_.push_back(v);
		return true;
	}

	bool WriteBool(bool v)
	{
		return WriteU8(v ? 1u : 0u);
	}

	bool WriteU16(uint16_t v)
	{
		if (!ok_)
			return false;
		buf_.push_back((uint8_t)(v & 0xFFu));
		buf_.push_back((uint8_t)((v >> 8) & 0xFFu));
		return true;
	}

	bool WriteU32(uint32_t v)
	{
		if (!ok_)
			return false;
		buf_.push_back((uint8_t)(v & 0xFFu));
		buf_.push_back((uint8_t)((v >> 8) & 0xFFu));
		buf_.push_back((uint8_t)((v >> 16) & 0xFFu));
		buf_.push_back((uint8_t)((v >> 24) & 0xFFu));
		return true;
	}

	bool WriteU64(uint64_t v)
	{
		if (!ok_)
			return false;
		for (int i = 0; i < 8; ++i)
			buf_.push_back((uint8_t)((v >> (i * 8)) & 0xFFu));
		return true;
	}

	bool WriteI32(int32_t v)
	{
		return WriteU32((uint32_t)v);
	}

	bool WriteI64(int64_t v)
	{
		return WriteU64((uint64_t)v);
	}

	bool WriteBytes(const void *data, size_t len)
	{
		if (!ok_)
			return false;
		if (len == 0)
			return true;
		if (!data) {
			ok_ = false;
			return false;
		}
		const uint8_t *p = static_cast<const uint8_t *>(data);
		buf_.insert(buf_.end(), p, p + len);
		return true;
	}

	bool BeginBlock(uint32_t tag, uint16_t version, uint16_t flags = 0)
	{
		if (!ok_)
			return false;
		if (!WriteU32(tag) || !WriteU16(version) || !WriteU16(flags))
			return false;
		const size_t size_offset = buf_.size();
		if (!WriteU32(0u))
			return false;
		block_stack_.push_back(size_offset);
		return true;
	}

	bool EndBlock()
	{
		if (!ok_ || block_stack_.empty()) {
			ok_ = false;
			return false;
		}
		const size_t size_offset = block_stack_.back();
		block_stack_.pop_back();
		const size_t payload_start = size_offset + 4u;
		if (buf_.size() < payload_start) {
			ok_ = false;
			return false;
		}
		const size_t payload_size = buf_.size() - payload_start;
		if (payload_size > 0xFFFFFFFFu) {
			ok_ = false;
			return false;
		}
		const uint32_t sz = (uint32_t)payload_size;
		buf_[size_offset + 0] = (uint8_t)(sz & 0xFFu);
		buf_[size_offset + 1] = (uint8_t)((sz >> 8) & 0xFFu);
		buf_[size_offset + 2] = (uint8_t)((sz >> 16) & 0xFFu);
		buf_[size_offset + 3] = (uint8_t)((sz >> 24) & 0xFFu);
		return true;
	}

	bool WriteBlock(uint32_t tag, uint16_t version, const void *payload,
	                size_t len, uint16_t flags = 0)
	{
		if (len > 0xFFFFFFFFu) {
			ok_ = false;
			return false;
		}
		return BeginBlock(tag, version, flags) &&
		       WriteBytes(payload, len) &&
		       EndBlock();
	}

private:
	std::vector<uint8_t> buf_;
	std::vector<size_t> block_stack_;
	bool ok_;
};

class DeviceStateReader {
public:
	DeviceStateReader()
	    : data_(NULL), size_(0), pos_(0), ok_(true) {}

	DeviceStateReader(const uint8_t *data, size_t size)
	    : data_(data), size_(size), pos_(0), ok_(data != NULL || size == 0) {}

	explicit DeviceStateReader(const std::vector<uint8_t> &vec)
	    : data_(vec.empty() ? NULL : &vec[0]),
	      size_(vec.size()),
	      pos_(0),
	      ok_(true) {}

	bool Ok() const { return ok_; }
	size_t Position() const { return pos_; }
	size_t Size() const { return size_; }
	size_t Remaining() const { return pos_ <= size_ ? (size_ - pos_) : 0; }
	bool AtEnd() const { return ok_ && pos_ == size_; }

	bool ExpectEOF()
	{
		if (!ok_ || pos_ != size_) {
			ok_ = false;
			return false;
		}
		return true;
	}

	bool ReadU8(uint8_t *out)
	{
		if (!ok_ || !out || Remaining() < 1u) {
			ok_ = false;
			return false;
		}
		*out = data_[pos_++];
		return true;
	}

	bool ReadBool(bool *out)
	{
		uint8_t b = 0;
		if (!ReadU8(&b) || b > 1u) {
			ok_ = false;
			return false;
		}
		*out = (b != 0);
		return true;
	}

	bool ReadU16(uint16_t *out)
	{
		if (!ok_ || !out || Remaining() < 2u) {
			ok_ = false;
			return false;
		}
		*out = (uint16_t)data_[pos_] |
		       ((uint16_t)data_[pos_ + 1] << 8);
		pos_ += 2u;
		return true;
	}

	bool ReadU32(uint32_t *out)
	{
		if (!ok_ || !out || Remaining() < 4u) {
			ok_ = false;
			return false;
		}
		*out = (uint32_t)data_[pos_] |
		       ((uint32_t)data_[pos_ + 1] << 8) |
		       ((uint32_t)data_[pos_ + 2] << 16) |
		       ((uint32_t)data_[pos_ + 3] << 24);
		pos_ += 4u;
		return true;
	}

	bool ReadU64(uint64_t *out)
	{
		if (!ok_ || !out || Remaining() < 8u) {
			ok_ = false;
			return false;
		}
		uint64_t v = 0;
		for (int i = 7; i >= 0; --i)
			v = (v << 8) | (uint64_t)data_[pos_ + (size_t)i];
		pos_ += 8u;
		*out = v;
		return true;
	}

	bool ReadI32(int32_t *out)
	{
		uint32_t u = 0;
		if (!ReadU32(&u))
			return false;
		*out = (int32_t)u;
		return true;
	}

	bool ReadI64(int64_t *out)
	{
		uint64_t u = 0;
		if (!ReadU64(&u))
			return false;
		*out = (int64_t)u;
		return true;
	}

	bool ReadBytes(void *out, size_t len)
	{
		if (!ok_)
			return false;
		if (len == 0)
			return true;
		if (!out || len > Remaining()) {
			ok_ = false;
			return false;
		}
		memcpy(out, data_ + pos_, len);
		pos_ += len;
		return true;
	}

	bool ReadAnyBlock(uint32_t *out_tag, uint16_t *out_version,
	                  uint16_t *out_flags, DeviceStateReader *sub)
	{
		if (!ok_ || !sub) {
			ok_ = false;
			return false;
		}
		uint32_t tag = 0;
		uint16_t version = 0;
		uint16_t flags = 0;
		uint32_t payload_size = 0;
		if (!ReadU32(&tag) || !ReadU16(&version) ||
		    !ReadU16(&flags) || !ReadU32(&payload_size))
			return false;
		if ((size_t)payload_size > Remaining()) {
			ok_ = false;
			return false;
		}
		*sub = DeviceStateReader(
		    payload_size ? (data_ + pos_) : NULL, (size_t)payload_size);
		pos_ += (size_t)payload_size;
		if (out_tag)
			*out_tag = tag;
		if (out_version)
			*out_version = version;
		if (out_flags)
			*out_flags = flags;
		return true;
	}

	bool ReadBlock(uint32_t expected_tag, uint16_t expected_version,
	               DeviceStateReader *sub, uint16_t *out_flags = NULL)
	{
		uint32_t tag = 0;
		uint16_t version = 0;
		uint16_t flags = 0;
		if (!ReadAnyBlock(&tag, &version, &flags, sub))
			return false;
		if (tag != expected_tag || version != expected_version) {
			ok_ = false;
			return false;
		}
		if (out_flags)
			*out_flags = flags;
		return true;
	}

private:
	const uint8_t *data_;
	size_t size_;
	size_t pos_;
	bool ok_;
};

#endif /* DEVICE_STATE_CODEC_H */
