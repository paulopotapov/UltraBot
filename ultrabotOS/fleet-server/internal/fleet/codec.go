package fleet

import (
	"strings"

	"google.golang.org/grpc/encoding"
	encodingproto "google.golang.org/grpc/encoding/proto"
	"google.golang.org/grpc/mem"
	"google.golang.org/protobuf/encoding/protowire"
	"google.golang.org/protobuf/proto"
	"google.golang.org/protobuf/reflect/protoreflect"
)

// Codec is the usual one, but text that is not valid UTF-8 does not end the stream. An agent would send the same message
// again after every reconnect and never get past it.
type Codec struct{}

func (Codec) Name() string { return encodingproto.Name }

func (Codec) Marshal(v any) (mem.BufferSlice, error) {
	return encoding.GetCodecV2(encodingproto.Name).Marshal(v)
}

func (Codec) Unmarshal(data mem.BufferSlice, v any) error {
	err := encoding.GetCodecV2(encodingproto.Name).Unmarshal(data, v)
	m, ok := v.(proto.Message)
	if err == nil || !ok {
		return err
	}
	if fixed, ok := validText(data.Materialize(), m.ProtoReflect().Descriptor()); ok {
		return proto.Unmarshal(fixed, m)
	}
	return err
}

// validText replaces invalid UTF-8 in every text field. It is false when the message is damaged in another way. Only
// messages known to the schema are followed, so its nesting is the limit.
func validText(in []byte, d protoreflect.MessageDescriptor) ([]byte, bool) {
	out := make([]byte, 0, len(in))
	for len(in) > 0 {
		num, typ, n := protowire.ConsumeTag(in)
		if n < 0 {
			return nil, false
		}
		size := protowire.ConsumeFieldValue(num, typ, in[n:])
		if size < 0 {
			return nil, false
		}
		field, value := d.Fields().ByNumber(num), in[n:n+size]
		if typ == protowire.BytesType && field != nil {
			content, _ := protowire.ConsumeBytes(value)
			switch field.Kind() {
			case protoreflect.StringKind:
				content = []byte(strings.ToValidUTF8(string(content), "\uFFFD"))
			case protoreflect.MessageKind:
				var ok bool
				if content, ok = validText(content, field.Message()); !ok {
					return nil, false
				}
			}
			value = protowire.AppendBytes(nil, content)
		}
		out = append(append(out, in[:n]...), value...)
		in = in[n+size:]
	}
	return out, true
}
