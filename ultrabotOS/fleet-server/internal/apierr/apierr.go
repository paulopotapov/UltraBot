// Package apierr carries errors that are safe to show to an API client.
package apierr

import (
	"errors"
	"fmt"
	"net/http"
)

type Error struct {
	Status  int
	Code    string
	Message string
}

func (e *Error) Error() string { return e.Code + ": " + e.Message }

func New(status int, code, format string, args ...any) *Error {
	return &Error{Status: status, Code: code, Message: fmt.Sprintf(format, args...)}
}

func NotFound(what string) *Error {
	return New(http.StatusNotFound, "not_found", "%s not found", what)
}

func Conflict(code, format string, args ...any) *Error {
	return New(http.StatusConflict, code, format, args...)
}

func Field(format string, args ...any) *Error {
	return New(http.StatusUnprocessableEntity, "invalid_field", format, args...)
}

func Bad(format string, args ...any) *Error {
	return New(http.StatusBadRequest, "invalid_request", format, args...)
}

func As(err error) (*Error, bool) {
	var e *Error
	ok := errors.As(err, &e)
	return e, ok
}
