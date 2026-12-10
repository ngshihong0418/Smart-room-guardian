// rainmaker_api.dart - ESP RainMaker public cloud client
//
// Login:
//   - Google sign-in : OAuth2 authorization-code flow on the public RainMaker
//                      Cognito domain (same client as the official Android app)
//   - Email/password : POST /v1/login2
// Data:
//   - GET  /v1/user/nodes?node_details=true      -> nodes, config, params, connectivity
//   - PUT  /v1/user/nodes/params?node_id=<id>     -> {"Room Light":{"Power":true}}
// Tokens are stored in SharedPreferences and refreshed automatically on HTTP 401.

import 'dart:convert';

import 'package:flutter_web_auth_2/flutter_web_auth_2.dart';
import 'package:http/http.dart' as http;
import 'package:shared_preferences/shared_preferences.dart';

import 'models.dart';

class RainMakerConfig {
  static const String baseUrl = 'https://api.rainmaker.espressif.com/v1';
  static const String authUrl = 'https://3pauth.rainmaker.espressif.com';
  static const String clientId = '1h7ujqjs8140n17v0ahb4n51m2';
  static const String redirectUri = 'rainmaker://com.espressif.rainmaker/success';
  static const String callbackScheme = 'rainmaker';
}

class ApiException implements Exception {
  final String message;
  final int? status;
  ApiException(this.message, [this.status]);
  @override
  String toString() => message;
}

class RainMakerApi {
  RainMakerApi._();
  static final RainMakerApi instance = RainMakerApi._();

  String? _access;
  String? _id;
  String? _refresh;
  String? _userName;
  String _mode = 'none'; // 'oauth' | 'password'
  bool _useIdToken = false;

  bool get isLoggedIn => _access != null && _refresh != null;
  String get loginMode => _mode;

  // ---------------------------------------------------------------- storage
  Future<void> load() async {
    final p = await SharedPreferences.getInstance();
    _access = p.getString('rm_access');
    _id = p.getString('rm_id');
    _refresh = p.getString('rm_refresh');
    _userName = p.getString('rm_user');
    _mode = p.getString('rm_mode') ?? 'none';
    _useIdToken = p.getBool('rm_use_id') ?? false;
  }

  Future<void> _save() async {
    final p = await SharedPreferences.getInstance();
    Future<void> put(String k, String? v) async {
      if (v == null) {
        await p.remove(k);
      } else {
        await p.setString(k, v);
      }
    }
    await put('rm_access', _access);
    await put('rm_id', _id);
    await put('rm_refresh', _refresh);
    await put('rm_user', _userName);
    await p.setString('rm_mode', _mode);
    await p.setBool('rm_use_id', _useIdToken);
  }

  Future<void> logout() async {
    _access = _id = _refresh = _userName = null;
    _mode = 'none';
    _useIdToken = false;
    await _save();
  }

  // ---------------------------------------------------------------- login
  /// Google sign-in through the RainMaker hosted login page.
  Future<void> loginWithGoogle() async {
    final url = Uri.parse('${RainMakerConfig.authUrl}/authorize').replace(
      queryParameters: {
        'identity_provider': 'Google',
        'redirect_uri': RainMakerConfig.redirectUri,
        'response_type': 'CODE',
        'client_id': RainMakerConfig.clientId,
      },
    );

    final String result;
    try {
      result = await FlutterWebAuth2.authenticate(
        url: url.toString(),
        callbackUrlScheme: RainMakerConfig.callbackScheme,
      );
    } catch (e) {
      throw ApiException('Google sign-in cancelled or blocked: $e');
    }

    final code = Uri.parse(result).queryParameters['code'];
    if (code == null || code.isEmpty) {
      throw ApiException('No authorization code returned. Try again.');
    }

    final tokens = await _postToken({
      'grant_type': 'authorization_code',
      'client_id': RainMakerConfig.clientId,
      'code': code,
      'redirect_uri': RainMakerConfig.redirectUri,
    });
    _access = tokens['access_token'] as String?;
    _id = tokens['id_token'] as String?;
    _refresh = tokens['refresh_token'] as String?;
    _mode = 'oauth';
    _useIdToken = false;
    if (_access == null || _refresh == null) {
      throw ApiException('Token exchange returned no tokens');
    }
    await _save();
  }

  /// Email + password accounts (not for Google/Apple sign-in accounts).
  Future<void> loginWithPassword(String email, String password) async {
    final res = await http.post(
      Uri.parse('${RainMakerConfig.baseUrl}/login2'),
      headers: {'Content-Type': 'application/json'},
      body: jsonEncode({'user_name': email, 'password': password}),
    );
    final j = _decode(res);
    if (res.statusCode != 200) {
      throw ApiException(j['description']?.toString() ?? 'Login failed', res.statusCode);
    }
    _access = j['accesstoken'] as String?;
    _id = j['idtoken'] as String?;
    _refresh = j['refreshtoken'] as String?;
    _userName = email;
    _mode = 'password';
    _useIdToken = false;
    await _save();
  }

  /// Cognito token endpoint: /token (official app), /oauth2/token (standard path) as fallback.
  Future<Map<String, dynamic>> _postToken(Map<String, String> form) async {
    http.Response? last;
    for (final path in ['/token', '/oauth2/token']) {
      final res = await http.post(Uri.parse('${RainMakerConfig.authUrl}$path'), body: form);
      if (res.statusCode == 200) {
        return _decode(res);
      }
      last = res;
    }
    throw ApiException('Token request failed (${last?.statusCode}): ${last?.body}', last?.statusCode);
  }

  Future<void> _refreshTokens() async {
    if (_refresh == null) throw ApiException('Session expired, please log in again', 401);
    if (_mode == 'oauth') {
      final t = await _postToken({
        'grant_type': 'refresh_token',
        'client_id': RainMakerConfig.clientId,
        'refresh_token': _refresh!,
      });
      _access = t['access_token'] as String? ?? _access;
      _id = t['id_token'] as String? ?? _id;
    } else {
      final res = await http.post(
        Uri.parse('${RainMakerConfig.baseUrl}/login2'),
        headers: {'Content-Type': 'application/json'},
        body: jsonEncode({'user_name': _userName, 'refreshtoken': _refresh}),
      );
      if (res.statusCode != 200) throw ApiException('Session expired, please log in again', 401);
      final j = _decode(res);
      _access = j['accesstoken'] as String? ?? _access;
      _id = j['idtoken'] as String? ?? _id;
    }
    await _save();
  }

  // ---------------------------------------------------------------- requests
  Map<String, dynamic> _decode(http.Response res) {
    try {
      final v = jsonDecode(res.body);
      return v is Map<String, dynamic> ? v : <String, dynamic>{'data': v};
    } catch (_) {
      return <String, dynamic>{'description': res.body};
    }
  }

  Future<http.Response> _send(String method, String path, {Map<String, String>? query, Object? body}) {
    final uri = Uri.parse('${RainMakerConfig.baseUrl}$path').replace(queryParameters: query);
    final headers = {
      'Authorization': (_useIdToken ? _id : _access) ?? '',
      'Content-Type': 'application/json',
    };
    final encoded = body == null ? null : jsonEncode(body);
    switch (method) {
      case 'PUT':
        return http.put(uri, headers: headers, body: encoded).timeout(const Duration(seconds: 15));
      default:
        return http.get(uri, headers: headers).timeout(const Duration(seconds: 15));
    }
  }

  /// Sends a request; on 401 refreshes the token, then tries the ID token once.
  Future<Map<String, dynamic>> _request(String method, String path,
      {Map<String, String>? query, Object? body}) async {
    var res = await _send(method, path, query: query, body: body);
    if (res.statusCode == 401) {
      await _refreshTokens();
      res = await _send(method, path, query: query, body: body);
      if (res.statusCode == 401 && _id != null && !_useIdToken) {
        _useIdToken = true; // some deployments authorise with the ID token
        await _save();
        res = await _send(method, path, query: query, body: body);
      }
    }
    final j = _decode(res);
    if (res.statusCode < 200 || res.statusCode >= 300) {
      throw ApiException(j['description']?.toString() ?? 'HTTP ${res.statusCode}', res.statusCode);
    }
    return j;
  }

  // ---------------------------------------------------------------- API
  Future<List<NodeState>> getNodes() async {
    final j = await _request('GET', '/user/nodes', query: {'node_details': 'true'});
    final list = (j['node_details'] as List?) ?? const [];
    return list.whereType<Map<String, dynamic>>().map(NodeState.fromJson).toList();
  }

  Future<void> setParams(String nodeId, Map<String, Map<String, dynamic>> params) async {
    await _request('PUT', '/user/nodes/params', query: {'node_id': nodeId}, body: params);
  }
}
