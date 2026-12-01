#include "Expression.h"

#include <cctype>
#include <cstdlib>
#include <cmath>

namespace {

constexpr size_t MAX_EXPRESSION_LENGTH = 256;
constexpr size_t MAX_NODES = 96;
constexpr uint8_t MAX_DEPTH = 32;

enum class TokenType : uint8_t {
  End, Name, Number, String, True, False,
  LParen, RParen, Not, And, Or, Eq, Ne, Lt, Le, Gt, Ge,
  Plus, Minus, Star, Slash, Comma,
};

struct Token {
  TokenType type = TokenType::End;
  String text;
  double number = 0;
};

}  // namespace

// Recursive-descent parser. It builds a small AST, never executes source text.
class ExpressionParser {
public:
  ExpressionParser(Expression& expression, const String& source)
      : _out(expression), _source(source) {}

  bool parse() {
    if (!_source.length()) return fail("expression is empty");
    if (_source.length() > MAX_EXPRESSION_LENGTH) return fail("expression is too long");
    next();
    if (_error.length()) return false;
    int root = parseOr(0);
    if (root < 0 || _error.length()) return false;
    if (_token.type != TokenType::End) return fail("unexpected token: " + _token.text);
    _out._root = root;
    return true;
  }

  const String& error() const { return _error; }

private:
  Expression& _out;
  String _source;
  size_t _pos = 0;
  Token _token;
  String _error;

  bool fail(const String& message) {
    if (!_error.length()) _error = message;
    return false;
  }

  int addNode(Expression::Node node) {
    if (_out._nodes.size() >= MAX_NODES) {
      fail("expression is too complex");
      return -1;
    }
    _out._nodes.push_back(std::move(node));
    return (int)_out._nodes.size() - 1;
  }

  int unary(Expression::Op op, int left) {
    if (left < 0) return -1;
    Expression::Node node;
    node.op = op;
    node.left = left;
    return addNode(std::move(node));
  }

  int binary(Expression::Op op, int left, int right) {
    if (left < 0 || right < 0) return -1;
    Expression::Node node;
    node.op = op;
    node.left = left;
    node.right = right;
    return addNode(std::move(node));
  }

  void next() {
    _token = Token();
    while (_pos < _source.length() && isspace((unsigned char)_source[_pos])) _pos++;
    if (_pos >= _source.length()) {
      _token.type = TokenType::End;
      return;
    }
    char c = _source[_pos];
    size_t start = _pos++;

    if (isalpha((unsigned char)c) || c == '_') {
      while (_pos < _source.length()) {
        char n = _source[_pos];
        if (!isalnum((unsigned char)n) && n != '_') break;
        _pos++;
      }
      _token.text = _source.substring(start, _pos);
      if (_token.text == "true") _token.type = TokenType::True;
      else if (_token.text == "false") _token.type = TokenType::False;
      else _token.type = TokenType::Name;
      return;
    }

    // Signs are operators (unary minus is parsed), so "a-5" is a subtraction.
    if (isdigit((unsigned char)c) || c == '.') {
      _pos = start;  // strtod must include the first digit (or decimal point)
      char* end = nullptr;
      _token.number = strtod(_source.c_str() + _pos, &end);
      if (end == _source.c_str() + _pos) {
        fail("invalid number");
        _token.type = TokenType::End;
        return;
      }
      _pos = end - _source.c_str();
      _token.text = _source.substring(start, _pos);
      _token.type = TokenType::Number;
      return;
    }

    if (c == '"' || c == '\'') {
      char quote = c;
      String value;
      bool closed = false;
      while (_pos < _source.length()) {
        char n = _source[_pos++];
        if (n == quote) { closed = true; break; }
        if (n == '\\' && _pos < _source.length()) {
          char escaped = _source[_pos++];
          if (escaped == 'n') value += '\n';
          else if (escaped == 'r') value += '\r';
          else if (escaped == 't') value += '\t';
          else value += escaped;
        } else {
          value += n;
        }
      }
      if (!closed) {
        fail("unterminated string");
        _token.type = TokenType::End;
        return;
      }
      _token.type = TokenType::String;
      _token.text = value;
      return;
    }

    _token.text = _source.substring(start, _pos);
    switch (c) {
      case '(': _token.type = TokenType::LParen; return;
      case ')': _token.type = TokenType::RParen; return;
      case '+': _token.type = TokenType::Plus; return;
      case '-': _token.type = TokenType::Minus; return;
      case '*': _token.type = TokenType::Star; return;
      case '/': _token.type = TokenType::Slash; return;
      case ',': _token.type = TokenType::Comma; return;
      case '&':
        if (_source[_pos] == '&') { _pos++; _token.type = TokenType::And; _token.text = "&&"; }
        else fail("expected &&");
        return;
      case '|':
        if (_source[_pos] == '|') { _pos++; _token.type = TokenType::Or; _token.text = "||"; }
        else fail("expected ||");
        return;
      case '!':
        if (_source[_pos] == '=') { _pos++; _token.type = TokenType::Ne; _token.text = "!="; }
        else _token.type = TokenType::Not;
        return;
      case '=':
        if (_source[_pos] == '=') { _pos++; _token.type = TokenType::Eq; _token.text = "=="; }
        else fail("expected ==");
        return;
      case '<':
        if (_source[_pos] == '=') { _pos++; _token.type = TokenType::Le; _token.text = "<="; }
        else _token.type = TokenType::Lt;
        return;
      case '>':
        if (_source[_pos] == '=') { _pos++; _token.type = TokenType::Ge; _token.text = ">="; }
        else _token.type = TokenType::Gt;
        return;
      default:
        fail("unexpected character: " + String(c));
    }
  }

  int parsePrimary(uint8_t depth) {
    if (depth > MAX_DEPTH) { fail("expression is nested too deeply"); return -1; }
    Expression::Node node;
    if (_token.type == TokenType::Number) {
      node.value = Value::num(_token.number);
      next();
      return addNode(std::move(node));
    }
    if (_token.type == TokenType::String) {
      node.value = Value::string(_token.text);
      next();
      return addNode(std::move(node));
    }
    if (_token.type == TokenType::True || _token.type == TokenType::False) {
      node.value = Value::boolean(_token.type == TokenType::True);
      next();
      return addNode(std::move(node));
    }
    if (_token.type == TokenType::Name) {
      String name = _token.text;
      next();
      if (_token.type == TokenType::LParen) return parseCall(name, depth);
      node.op = Expression::Op::Name;
      node.name = name;
      return addNode(std::move(node));
    }
    if (_token.type == TokenType::LParen) {
      next();
      int inside = parseOr(depth + 1);
      if (inside < 0) return -1;
      if (_token.type != TokenType::RParen) { fail("expected )"); return -1; }
      next();
      return inside;
    }
    fail("expected a value, name or (");
    return -1;
  }

  // abs(x), min(a, b), max(a, b). Unknown functions are compile errors.
  int parseCall(const String& name, uint8_t depth) {
    Expression::Op op;
    size_t arity;
    if (name == "abs") { op = Expression::Op::Abs; arity = 1; }
    else if (name == "min") { op = Expression::Op::Min; arity = 2; }
    else if (name == "max") { op = Expression::Op::Max; arity = 2; }
    else { fail("unknown function: " + name); return -1; }
    next();  // (
    int args[2] = {-1, -1};
    for (size_t i = 0; i < arity; i++) {
      if (i) {
        if (_token.type != TokenType::Comma) { fail(name + "() needs " + String((int)arity) + " arguments"); return -1; }
        next();
      }
      args[i] = parseOr(depth + 1);
      if (args[i] < 0) return -1;
    }
    if (_token.type != TokenType::RParen) { fail(name + "() needs " + String((int)arity) + " arguments"); return -1; }
    next();
    return arity == 1 ? unary(op, args[0]) : binary(op, args[0], args[1]);
  }

  int parseUnary(uint8_t depth) {
    if (depth > MAX_DEPTH) { fail("expression is nested too deeply"); return -1; }
    if (_token.type == TokenType::Not) {
      next();
      return unary(Expression::Op::Not, parseUnary(depth + 1));
    }
    if (_token.type == TokenType::Minus) {
      next();
      return unary(Expression::Op::Neg, parseUnary(depth + 1));
    }
    if (_token.type == TokenType::Plus) {
      next();
      return parseUnary(depth + 1);
    }
    return parsePrimary(depth);
  }

  int parseMultiplicative(uint8_t depth) {
    int left = parseUnary(depth);
    while (left >= 0) {
      Expression::Op op;
      if (_token.type == TokenType::Star) op = Expression::Op::Mul;
      else if (_token.type == TokenType::Slash) op = Expression::Op::Div;
      else return left;
      next();
      left = binary(op, left, parseUnary(depth));
    }
    return -1;
  }

  int parseAdditive(uint8_t depth) {
    int left = parseMultiplicative(depth);
    while (left >= 0) {
      Expression::Op op;
      if (_token.type == TokenType::Plus) op = Expression::Op::Add;
      else if (_token.type == TokenType::Minus) op = Expression::Op::Sub;
      else return left;
      next();
      left = binary(op, left, parseMultiplicative(depth));
    }
    return -1;
  }

  int parseRelational(uint8_t depth) {
    int left = parseAdditive(depth);
    while (left >= 0) {
      Expression::Op op;
      if (_token.type == TokenType::Lt) op = Expression::Op::Lt;
      else if (_token.type == TokenType::Le) op = Expression::Op::Le;
      else if (_token.type == TokenType::Gt) op = Expression::Op::Gt;
      else if (_token.type == TokenType::Ge) op = Expression::Op::Ge;
      else return left;
      next();
      left = binary(op, left, parseAdditive(depth));
    }
    return -1;
  }

  int parseEquality(uint8_t depth) {
    int left = parseRelational(depth);
    while (left >= 0) {
      Expression::Op op;
      if (_token.type == TokenType::Eq) op = Expression::Op::Eq;
      else if (_token.type == TokenType::Ne) op = Expression::Op::Ne;
      else return left;
      next();
      left = binary(op, left, parseRelational(depth));
    }
    return -1;
  }

  int parseAnd(uint8_t depth) {
    int left = parseEquality(depth);
    while (left >= 0 && _token.type == TokenType::And) {
      next();
      left = binary(Expression::Op::And, left, parseEquality(depth));
    }
    return left;
  }

  int parseOr(uint8_t depth) {
    int left = parseAnd(depth);
    while (left >= 0 && _token.type == TokenType::Or) {
      next();
      left = binary(Expression::Op::Or, left, parseAnd(depth));
    }
    return left;
  }
};

// -1 unknown, 0 false, 1 true. Strings do not have a truth value.
int truth(const Value& value) {
  if (value.type == ValueType::Bool || value.type == ValueType::Number)
    return value.number == 0 ? 0 : 1;
  return -1;
}

Value compare(Expression::Op op, const Value& a, const Value& b) {
  if (a.type == ValueType::Unknown || b.type == ValueType::Unknown) return Value::unknown();
  bool stringEquality = (op == Expression::Op::Eq || op == Expression::Op::Ne) &&
                        a.type == ValueType::String && b.type == ValueType::String;
  if (stringEquality) {
    bool equal = a.text == b.text;
    return Value::boolean(op == Expression::Op::Eq ? equal : !equal);
  }
  bool numericA = a.type == ValueType::Number || a.type == ValueType::Bool;
  bool numericB = b.type == ValueType::Number || b.type == ValueType::Bool;
  if (!numericA || !numericB) return Value::unknown();
  switch (op) {
    case Expression::Op::Eq: return Value::boolean(a.number == b.number);
    case Expression::Op::Ne: return Value::boolean(a.number != b.number);
    case Expression::Op::Lt: return Value::boolean(a.number < b.number);
    case Expression::Op::Le: return Value::boolean(a.number <= b.number);
    case Expression::Op::Gt: return Value::boolean(a.number > b.number);
    case Expression::Op::Ge: return Value::boolean(a.number >= b.number);
    default: return Value::unknown();
  }
}

// Numbers and booleans take part in arithmetic; strings and UNKNOWN do not.
bool numeric(const Value& value, double& out) {
  if (value.type != ValueType::Number && value.type != ValueType::Bool) return false;
  out = value.number;
  return true;
}

Value arithmetic(Expression::Op op, const Value& a, const Value& b) {
  double x, y;
  if (!numeric(a, x)) return Value::unknown();
  if (op == Expression::Op::Neg) return Value::num(-x);
  if (op == Expression::Op::Abs) return Value::num(std::fabs(x));
  if (!numeric(b, y)) return Value::unknown();
  double result;
  switch (op) {
    case Expression::Op::Add: result = x + y; break;
    case Expression::Op::Sub: result = x - y; break;
    case Expression::Op::Mul: result = x * y; break;
    case Expression::Op::Div:
      if (y == 0) return Value::unknown();
      result = x / y;
      break;
    case Expression::Op::Min: result = x < y ? x : y; break;
    case Expression::Op::Max: result = x > y ? x : y; break;
    default: return Value::unknown();
  }
  return std::isfinite(result) ? Value::num(result) : Value::unknown();
}

bool Expression::compile(const String& source, String& error) {
  _source = source;
  _nodes.clear();
  _root = -1;
  ExpressionParser parser(*this, source);
  bool ok = parser.parse();
  error = parser.error();
  if (!ok) {
    _nodes.clear();
    _root = -1;
  }
  return ok;
}

Value Expression::evalNode(int index, const ValueResolver& resolver) const {
  if (index < 0 || index >= (int)_nodes.size()) return Value::unknown();
  const Node& node = _nodes[index];
  switch (node.op) {
    case Op::Constant: return node.value;
    case Op::Name: {
      Value value;
      if (!resolver(node.name, value)) return Value::unknown();
      return value;
    }
    case Op::Not: {
      int value = truth(evalNode(node.left, resolver));
      return value < 0 ? Value::unknown() : Value::boolean(!value);
    }
    case Op::And: {
      int left = truth(evalNode(node.left, resolver));
      if (left == 0) return Value::boolean(false);  // short-circuit
      int right = truth(evalNode(node.right, resolver));
      if (right == 0) return Value::boolean(false);
      if (left == 1 && right == 1) return Value::boolean(true);
      return Value::unknown();
    }
    case Op::Or: {
      int left = truth(evalNode(node.left, resolver));
      if (left == 1) return Value::boolean(true);  // short-circuit
      int right = truth(evalNode(node.right, resolver));
      if (right == 1) return Value::boolean(true);
      if (left == 0 && right == 0) return Value::boolean(false);
      return Value::unknown();
    }
    case Op::Eq:
    case Op::Ne:
    case Op::Lt:
    case Op::Le:
    case Op::Gt:
    case Op::Ge:
      return compare(node.op, evalNode(node.left, resolver), evalNode(node.right, resolver));
    case Op::Neg:
    case Op::Abs:
      return arithmetic(node.op, evalNode(node.left, resolver), Value::unknown());
    case Op::Add:
    case Op::Sub:
    case Op::Mul:
    case Op::Div:
    case Op::Min:
    case Op::Max:
      return arithmetic(node.op, evalNode(node.left, resolver), evalNode(node.right, resolver));
  }
  return Value::unknown();
}

Value Expression::evaluate(const ValueResolver& resolver) const {
  if (_root < 0) return Value::unknown();
  Value value = evalNode(_root, resolver);
  if (value.type != ValueType::Bool && value.type != ValueType::Number)
    return Value::unknown();
  return Value::boolean(value.number != 0);
}

std::vector<String> Expression::variables() const {
  std::vector<String> names;
  for (const auto& node : _nodes) {
    if (node.op != Op::Name) continue;
    bool seen = false;
    for (const auto& name : names) if (name == node.name) { seen = true; break; }
    if (!seen) names.push_back(node.name);
  }
  return names;
}
