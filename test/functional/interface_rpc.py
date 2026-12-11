#!/usr/bin/env python3
# Copyright (c) 2018-2022 The Bitcoin Core developers
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test JSON-RPC 1.1 and 2.0 requests, replies and HTTP status codes.

The batch, status code and notification cases follow Bitcoin Core's
interface_rpc.py (bitcoin#27101). On top of those, this test checks that:
- a single request runs exactly once and gets its own result back;
- the test framework's AuthServiceProxy parses 1.1 and 2.0 replies.
"""

from dataclasses import dataclass
import json
from typing import Optional

from test_framework.authproxy import AuthServiceProxy, JSONRPCException
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal


RPC_INVALID_ADDRESS_OR_KEY = -5
RPC_INVALID_PARAMETER      = -8
RPC_METHOD_NOT_FOUND       = -32601
RPC_INVALID_REQUEST        = -32600
RPC_PARSE_ERROR            = -32700


@dataclass
class BatchOptions:
    version: Optional[int] = None
    notification: bool = False
    request_fields: Optional[dict] = None
    response_fields: Optional[dict] = None


def format_request(options, idx, fields):
    request = {}
    if options.version == 1:
        request.update(version="1.1")
    elif options.version == 2:
        request.update(jsonrpc="2.0")
    elif options.version is not None:
        raise NotImplementedError(f"Unknown JSONRPC version {options.version}")
    if not options.notification:
        request.update(id=idx)
    request.update(fields)
    if options.request_fields:
        request.update(options.request_fields)
    return request


def format_response(options, idx, fields):
    invalid_request = fields.get("error", {}).get("code") == RPC_INVALID_REQUEST
    if options.version == 2 and options.notification and not invalid_request:
        return None
    response = {"id": None if options.notification else idx}
    if options.version == 2:
        response.update(jsonrpc="2.0")
    else:
        response.update(result=None, error=None)
    response.update(fields)
    if options.response_fields:
        response.update(options.response_fields)
    return response


def send_raw_rpc(node, raw_body):
    """Send a raw request body. Returns (parsed reply or None, HTTP status)."""
    return node._request("POST", "/", raw_body)


def send_json_rpc(node, body):
    raw = json.dumps(body).encode("utf-8")
    return send_raw_rpc(node, raw)


def expect_http_rpc_status(expected_http_status, expected_rpc_error_code, node, method, params, version=1, notification=False):
    req = format_request(BatchOptions(version, notification), 0, {"method": method, "params": params})
    response, status = send_json_rpc(node, req)

    if expected_rpc_error_code is not None:
        assert_equal(response["error"]["code"], expected_rpc_error_code)

    assert_equal(status, expected_http_status)


def assert_proxy_error(code, message, http_status, fun, *args):
    """Check the JSONRPCException that AuthServiceProxy raises for a failed call."""
    try:
        fun(*args)
    except JSONRPCException as e:
        assert_equal(e.error["code"], code)
        assert_equal(e.error["message"], message)
        assert_equal(e.http_status, http_status)
    else:
        raise AssertionError("No JSONRPCException raised")


class JSONRPC2Proxy(AuthServiceProxy):
    """The framework's AuthServiceProxy, but sending JSON-RPC 2.0 requests."""
    def get_request(self, *args, **argsn):
        request = super().get_request(*args, **argsn)
        del request["version"]
        request["jsonrpc"] = "2.0"
        return request


class RPCInterfaceTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True

    def test_single_requests_run_once(self):
        node = self.nodes[0]
        self.log.info("Testing that a single request runs once and returns its result...")
        cases = [
            BatchOptions(),                                  # no version field
            BatchOptions(version=1),                         # "version": "1.1"
            BatchOptions(request_fields={"jsonrpc": "1.0"}),  # legacy "jsonrpc": "1.0"
            BatchOptions(version=2),                         # "jsonrpc": "2.0"
        ]
        for idx, options in enumerate(cases, 1):
            height = node.getblockcount()
            request = format_request(options, idx, {"method": "generate", "params": [1]})
            response, status = send_json_rpc(node, request)
            assert_equal(status, 200)
            assert_equal(node.getblockcount(), height + 1)
            assert_equal(response, format_response(options, idx, {"result": [node.getbestblockhash()]}))

        self.log.info("Testing that the members of a single request are not run as requests...")
        # Without the braces around the batch branch in HTTPReq_JSONRPC, the
        # members of a single request object were parsed as batch entries,
        # so the object used as "id" here ran as a second "generate".
        height = node.getblockcount()
        nested = {"method": "generate", "params": [1]}
        response, status = send_json_rpc(node, {"method": "generate", "params": [1], "id": nested})
        assert_equal(status, 200)
        assert_equal(node.getblockcount(), height + 1)
        assert_equal(response, {"result": [node.getbestblockhash()], "error": None, "id": nested})

        self.log.info("Testing that a batch runs each entry once, in order...")
        height = node.getblockcount()
        response, status = send_json_rpc(node, [
            {"jsonrpc": "2.0", "id": 1, "method": "generate", "params": [1]},
            {"jsonrpc": "2.0", "id": 2, "method": "getblockcount"},
        ])
        assert_equal(status, 200)
        assert_equal(node.getblockcount(), height + 1)
        assert_equal(response, [
            {"jsonrpc": "2.0", "id": 1, "result": [node.getbestblockhash()]},
            {"jsonrpc": "2.0", "id": 2, "result": height + 1},
        ])

    def test_authproxy_reply_parsing(self):
        node = self.nodes[0]
        self.log.info("Testing that AuthServiceProxy parses JSON-RPC 1.1 replies...")
        # The framework sends 1.1 requests, so pivxd answers in the 1.1 format.
        request = node.getblockcount.get_request()
        assert_equal(request["version"], "1.1")
        assert "jsonrpc" not in request
        response, status = send_json_rpc(node, request)
        assert_equal(status, 200)
        assert_equal(response, {"result": node.getblockcount(), "error": None, "id": request["id"]})
        height = node.getblockcount()
        assert_equal(node.generate(1), [node.getbestblockhash()])
        assert_equal(node.getblockcount(), height + 1)
        # A 1.1 error reply comes with an HTTP error status and keeps the server's code and message.
        assert_proxy_error(RPC_INVALID_PARAMETER, "Block height out of range", 500, node.getblockhash, height + 10)
        assert_proxy_error(RPC_METHOD_NOT_FOUND, "Method not found: invalidmethod", 404, node.invalidmethod)

        self.log.info("Testing that AuthServiceProxy parses JSON-RPC 2.0 replies...")
        height = node.getblockcount()
        assert_equal(JSONRPC2Proxy(node.url, "getblockcount")(), height)
        assert_equal(JSONRPC2Proxy(node.url, "generate")(1), [node.getbestblockhash()])
        assert_equal(node.getblockcount(), height + 1)
        # A 2.0 error reply comes with HTTP 200 and has no "result" field.
        assert_proxy_error(RPC_INVALID_PARAMETER, "Block height out of range", 200, JSONRPC2Proxy(node.url, "getblockhash"), height + 10)
        assert_proxy_error(RPC_METHOD_NOT_FOUND, "Method not found: invalidmethod", 200, JSONRPC2Proxy(node.url, "invalidmethod"))

        self.log.info("Testing AuthServiceProxy.batch()...")
        replies = node.batch([node.getblockcount.get_request(), node.getbestblockhash.get_request()])
        assert_equal([r["result"] for r in replies], [node.getblockcount(), node.getbestblockhash()])
        assert_equal([r["error"] for r in replies], [None, None])

    def test_batch_request(self, call_options):
        node = self.nodes[0]
        calls = [
            # A basic request that will work fine.
            {"method": "getblockcount"},
            # Request that will fail.  The whole batch request should still
            # work fine.
            {"method": "invalidmethod"},
            # Another call that should succeed.
            {"method": "getblockhash", "params": [0]},
            # Invalid request format
            {"pizza": "sausage"}
        ]
        results = [
            {"result": node.getblockcount()},
            {"error": {"code": RPC_METHOD_NOT_FOUND, "message": "Method not found: invalidmethod"}},
            {"result": node.getblockhash(0)},
            {"error": {"code": RPC_INVALID_REQUEST, "message": "Missing method"}},
        ]

        request = []
        response = []
        for idx, (call, result) in enumerate(zip(calls, results), 1):
            options = call_options(idx)
            if options is None:
                continue
            request.append(format_request(options, idx, call))
            r = format_response(options, idx, result)
            if r is not None:
                response.append(r)

        rpc_response, http_status = send_json_rpc(node, request)
        if len(response) == 0 and len(request) > 0:
            assert_equal(http_status, 204)
            assert_equal(rpc_response, None)
        else:
            assert_equal(http_status, 200)
            assert_equal(rpc_response, response)

    def test_batch_requests(self):
        node = self.nodes[0]
        self.log.info("Testing the legacy empty batch response...")
        assert_equal(send_json_rpc(node, []), ([], 200))

        self.log.info("Testing a nonempty batch containing only notifications...")
        height = node.getblockcount()
        generate = {"jsonrpc": "2.0", "method": "generate", "params": [1]}
        assert_equal(send_json_rpc(node, [generate, generate]), (None, 204))
        assert_equal(node.getblockcount(), height + 2)

        self.log.info("Testing that an invalid entry gets its own error and null id...")
        query = {"jsonrpc": "2.0", "method": "getblockcount"}
        invalid = {"result": None, "id": None,
                   "error": {"code": RPC_INVALID_REQUEST, "message": "Invalid Request object"}}
        assert_equal(send_json_rpc(node, [query, None]), ([invalid], 200))
        query["id"] = "height"
        result = {"jsonrpc": "2.0", "id": "height", "result": node.getblockcount()}
        assert_equal(send_json_rpc(node, [query, None]), ([result, invalid], 200))

        self.log.info("Testing basic JSON-RPC 2.0 batch request...")
        self.test_batch_request(lambda idx: BatchOptions(version=2))

        self.log.info("Testing JSON-RPC 2.0 batch with notifications...")
        self.test_batch_request(lambda idx: BatchOptions(version=2, notification=idx < 2))

        self.log.info("Testing notifications mixed with an invalid request without an id...")
        self.test_batch_request(lambda idx: BatchOptions(version=2, notification=True))

        # JSONRPC 1.1 does not support batch requests, but test them for backwards compatibility.
        self.log.info("Testing nonstandard JSON-RPC 1.1 batch request...")
        self.test_batch_request(lambda idx: BatchOptions(version=1))

        self.log.info("Testing nonstandard mixed JSON-RPC 1.1/2.0 batch request...")
        self.test_batch_request(lambda idx: BatchOptions(version=2 if idx % 2 else 1))

        self.log.info("Testing nonstandard batch request without version numbers...")
        self.test_batch_request(lambda idx: BatchOptions())

        self.log.info("Testing nonstandard batch request without version numbers or ids...")
        self.test_batch_request(lambda idx: BatchOptions(notification=True))

        self.log.info("Testing nonstandard jsonrpc 1.0 version number is accepted...")
        self.test_batch_request(lambda idx: BatchOptions(request_fields={"jsonrpc": "1.0"}))

        self.log.info("Testing unrecognized jsonrpc version number is rejected...")
        self.test_batch_request(lambda idx: BatchOptions(
            request_fields={"jsonrpc": "2.1"},
            response_fields={"result": None, "error": {"code": RPC_INVALID_REQUEST, "message": "JSON-RPC version not supported"}}))

    def test_http_status_codes(self):
        node = self.nodes[0]
        self.log.info("Testing HTTP status codes for JSON-RPC 1.1 requests...")
        # OK
        expect_http_rpc_status(200, None,                  node, "getblockhash", [0])
        # Errors
        expect_http_rpc_status(404, RPC_METHOD_NOT_FOUND,  node, "invalidmethod", [])
        expect_http_rpc_status(500, RPC_INVALID_PARAMETER, node, "getblockhash", [42])
        # force-send empty request
        response, status = send_raw_rpc(node, b"")
        assert_equal(response, {"id": None, "result": None, "error": {"code": RPC_PARSE_ERROR, "message": "Parse error"}})
        assert_equal(status, 500)
        # force-send invalidly formatted request
        response, status = send_raw_rpc(node, b"this is bad")
        assert_equal(response, {"id": None, "result": None, "error": {"code": RPC_PARSE_ERROR, "message": "Parse error"}})
        assert_equal(status, 500)
        # force-send valid JSON that is neither a request object nor a batch
        response, status = send_raw_rpc(node, b"42")
        assert_equal(response, {"id": None, "result": None, "error": {"code": RPC_PARSE_ERROR, "message": "Top-level object parse error"}})
        assert_equal(status, 500)

        self.log.info("Testing HTTP status codes for JSON-RPC 2.0 requests...")
        # OK
        expect_http_rpc_status(200, None,                   node, "getblockhash", [0],  2, False)
        # RPC errors but not HTTP errors
        expect_http_rpc_status(200, RPC_METHOD_NOT_FOUND,   node, "invalidmethod", [],  2, False)
        expect_http_rpc_status(200, RPC_INVALID_PARAMETER,  node, "getblockhash", [42], 2, False)
        # force-send invalidly formatted requests
        response, status = send_json_rpc(node, {"jsonrpc": 2, "method": "getblockcount"})
        invalid_version = {"id": None, "result": None,
                           "error": {"code": RPC_INVALID_REQUEST, "message": "jsonrpc field must be a string"}}
        assert_equal((response, status), (invalid_version, 400))
        assert_equal(send_json_rpc(node, {"jsonrpc": None, "method": "getblockcount"}), (invalid_version, 400))
        response, status = send_json_rpc(node, {"jsonrpc": "3.0", "method": "getblockcount"})
        assert_equal(response, {"id": None, "result": None, "error": {"code": RPC_INVALID_REQUEST, "message": "JSON-RPC version not supported"}})
        assert_equal(status, 400)

        self.log.info("Testing HTTP status codes for JSON-RPC 2.0 notifications...")
        # Not notification: id exists
        response, status = send_json_rpc(node, {"jsonrpc": "2.0", "id": None, "method": "getblockcount"})
        assert_equal(response["result"], node.getblockcount())
        assert_equal(status, 200)
        # Not notification: JSON 1.1
        expect_http_rpc_status(200, None,                   node, "getblockcount", [],  1)
        # Not notification: has "id" field
        expect_http_rpc_status(200, None,                   node, "getblockcount", [],  2, False)
        block_count = node.getblockcount()
        # Notification response status code: HTTP_NO_CONTENT
        expect_http_rpc_status(204, None,                   node, "generatetoaddress", [1, node.getnewaddress()],  2, True)
        # The command worked even though there was no response
        assert_equal(block_count + 1, node.getblockcount())
        # No error response for notifications even if they are invalid
        expect_http_rpc_status(204, None,                   node, "generatetoaddress", [1, "invalid_address"], 2, True)
        # Sanity check: command was not executed
        assert_equal(block_count + 1, node.getblockcount())
        # Sanity check: the same call fails when it is not a notification
        expect_http_rpc_status(200, RPC_INVALID_ADDRESS_OR_KEY, node, "generatetoaddress", [1, "invalid_address"], 2, False)
        assert_equal(block_count + 1, node.getblockcount())

    def run_test(self):
        self.test_batch_requests()
        self.test_http_status_codes()
        self.test_single_requests_run_once()
        self.test_authproxy_reply_parsing()


if __name__ == '__main__':
    RPCInterfaceTest().main()
