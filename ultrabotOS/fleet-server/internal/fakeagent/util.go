package fakeagent

import (
	"encoding/pem"

	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
)

func pemKey(der []byte) []byte {
	return pem.EncodeToMemory(&pem.Block{Type: "EC PRIVATE KEY", Bytes: der})
}

func permanent(err error) bool {
	switch status.Code(err) {
	case codes.PermissionDenied, codes.InvalidArgument, codes.OutOfRange, codes.Internal:
		return true
	}
	return false
}
