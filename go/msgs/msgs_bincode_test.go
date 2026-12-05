// Copyright 2026 XTX Markets Technologies Limited
//
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

package msgs

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"reflect"
	"testing"

	"github.com/XTXMarkets/ternfs/go/core/bincode"
)

func TestLen32ScalarListTruncationDoesNotAllocateDeclaredLength(t *testing.T) {
	// Large enough to expose eager allocation, but safe even before the fix.
	const count = 1 << 16
	for _, payloadSize := range []int{0, 3, 8, 11} {
		data := binary.LittleEndian.AppendUint32(nil, count)
		data = append(data, make([]byte, payloadSize)...)
		var response BlockServicesNeedingMigrationResp
		err := bincode.Unpack(data, &response)
		if !errors.Is(err, io.EOF) && !errors.Is(err, io.ErrUnexpectedEOF) {
			t.Fatalf("payload %d: error %v, want truncated list", payloadSize, err)
		}
		if cap(response.BlockServices) > 2 {
			t.Fatalf("payload %d: allocated %d elements for at most two decoded IDs", payloadSize, cap(response.BlockServices))
		}
	}
}

func TestLen32StructListTruncationDoesNotAllocateDeclaredLength(t *testing.T) {
	const count = 1 << 16
	for _, payloadSize := range []int{0, 7, 32, 39} {
		data := binary.LittleEndian.AppendUint32(nil, count)
		data = append(data, make([]byte, payloadSize)...)
		var response BlockServiceAvailableSpaceResp
		err := bincode.Unpack(data, &response)
		if !errors.Is(err, io.EOF) && !errors.Is(err, io.ErrUnexpectedEOF) {
			t.Fatalf("payload %d: error %v, want truncated list", payloadSize, err)
		}
		if cap(response.BlockServices) > 2 {
			t.Fatalf("payload %d: allocated %d elements for at most two decoded records", payloadSize, cap(response.BlockServices))
		}
	}
}

func TestLen32LargeListDecodeAndReuse(t *testing.T) {
	want := BlockServicesNeedingMigrationResp{BlockServices: make([]BlockServiceId, 1<<16)}
	for i := range want.BlockServices {
		want.BlockServices[i] = BlockServiceId(i + 1)
	}
	data, err := bincode.Pack(&want)
	if err != nil {
		t.Fatal(err)
	}
	response := BlockServicesNeedingMigrationResp{BlockServices: make([]BlockServiceId, 1, len(want.BlockServices))}
	first := &response.BlockServices[0]
	// The decoder must also work with streaming readers that expose no Len method.
	reader := struct{ io.Reader }{bytes.NewReader(data)}
	if err := response.Unpack(reader); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(response.BlockServices, want.BlockServices) {
		t.Fatal("large list did not round-trip")
	}
	if &response.BlockServices[0] != first {
		t.Fatal("decoder discarded reusable backing storage")
	}
	if err := bincode.Unpack(make([]byte, 4), &response); err != nil {
		t.Fatal(err)
	}
	if len(response.BlockServices) != 0 || cap(response.BlockServices) != len(want.BlockServices) {
		t.Fatal("empty list did not reset the length while preserving capacity")
	}
	var empty BlockServicesNeedingMigrationResp
	if err := bincode.Unpack(make([]byte, 4), &empty); err != nil {
		t.Fatal(err)
	}
	if empty.BlockServices == nil {
		t.Fatal("empty decoded list must remain non-nil")
	}
}
