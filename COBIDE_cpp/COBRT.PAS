program CobRt;
{ COB64 run-time library. Compiled to 64-bit Microsoft Assembly with TPC64;
  COB64 copies the routines a COBOL program needs into its output.
  Routines whose names start with CB_ are called by compiled COBOL code. }

const
  { field kinds }
  kAlnum = 0;  kDisp = 1;  kBin = 2;  kPack = 3;  kFlt = 4;  kDbl = 5;
  kNumEd = 6;  kAlEd = 7;  kGroup = 9;
  { field flags }
  fSign = 1;  fLead = 2;  fSep = 4;  fBlankZ = 8;  fJust = 16;  fNative = 32;
  { store options }
  oRound = 1;  oSize = 2;
  Base = 1000000000;
  ML = 15;

type
  TBytes = array[0..1999999999] of Byte;      PB = ^TBytes;
  PInt = ^Integer;  PLong = ^LongInt;  PI64 = ^Int64;  PShort = ^ShortInt;
  PSingle = ^Single;  PDouble = ^Double;
  PP = ^Pointer;  TNames = array[0..9999] of PB;  PNames = ^TNames;
  PDesc = ^TDesc;
  TDesc = record
    Kind, Flags, Digits: Byte;  Scale: ShortInt;
    Size: LongInt;  Pic: PB;  PicLen: LongInt;
  end;
  TDec = record
    Neg: Boolean;  Scale, N: LongInt;
    D: array[0..ML] of LongInt;
  end;
  TDig = record
    N, Scale: LongInt;  Neg: Boolean;
    C: array[0..159] of Byte;
  end;

var
  DS: array[0..2099] of TDec;  SP: LongInt;       { the decimal stack }
  ReturnCode: LongInt; Tally: LongInt;
  CurSym, DecPt: Char;
  FnLen: LongInt;  FnBuf: array[0..7] of Pointer;  FnNext: LongInt;  FnCap: array[0..7] of LongInt;
  P10: array[0..18] of Int64;
  PerfStack: array[0..16383] of Int64;  PerfPtr: Int64;
  InitDone: Boolean;

procedure GetLocalTime(p: Pointer); external 'kernel32.dll';
function SetFilePointerEx(h, d: Int64; np: Pointer; m: LongInt): LongInt; external 'kernel32.dll';
function SetEndOfFile(h: Int64): LongInt; external 'kernel32.dll';
procedure Sleep(n: LongInt); external 'kernel32.dll';

{ ------------------------------------------------------------ helpers ---- }
function At(p: Pointer; n: LongInt): PB;
begin At := PB(Int64(p) + n); end;

var Capt: PB;  CaptN: LongInt;                            { when set, Say collects the text there }
procedure Say(const s: string);
var i: LongInt;
begin
  if Capt = nil then _PutBuf(Output, @s[1], Length(s))
  else for i := 1 to Length(s) do begin Capt^[CaptN] := Ord(s[i]); Inc(CaptN); end;
end;

procedure CB_Init;
var i: LongInt;
begin
  if InitDone then Exit;
  InitDone := True;
  CurSym := '$';  DecPt := '.';
  P10[0] := 1;
  for i := 1 to 18 do P10[i] := P10[i - 1] * 10;
  PerfPtr := Int64(@PerfStack) + 16;
  Randomize;
end;

procedure CB_Stop;
begin Halt(ReturnCode); end;

function CB_Alloc(n: Int64): Pointer;                    { zeroed memory }
begin
  if n < 1 then n := 1;
  CB_Alloc := HeapAlloc(GetProcessHeap, 8, n);
end;
procedure CB_Free(p: Pointer);
var r: LongInt;
begin if p <> nil then r := HeapFree(GetProcessHeap, 0, p); end;
var SrcNames: PNames;                                    { source files other than the main one }
procedure CB_Fatal(msg: Pointer; n, line: LongInt);
var s: string; q: PB; k: LongInt;
begin
  _WEnd(Output);
  Say('COBOL run-time error');
  if line > 0 then begin
    Str(line and $FFFFF, s);  Say(' at line ' + s);
    if (line shr 20 > 0) and (SrcNames <> nil) then begin
      q := SrcNames^[line shr 20 - 1];  Say(' of ');
      k := 0;  while q^[k] <> 0 do Inc(k);
      _PutBuf(Output, q, k);
    end;
  end;
  Say(': ');
  _PutBuf(Output, msg, n);
  _WLn(Output);
  Halt(1);
end;

procedure Fatal(const s: string; line: LongInt);
begin CB_Fatal(@s[1], Length(s), line); end;

procedure CB_Sub(v, lo, hi: Int64; line: LongInt);
var a, b: string;
begin
  if (v >= lo) and (v <= hi) then Exit;
  Str(v, a);  Str(hi, b);
  Fatal('subscript ' + a + ' is out of range (1 to ' + b + ')', line);
end;

procedure CB_RefChk(pos, len, size: Int64; line: LongInt);
var a, b, c: string;
begin
  if (pos >= 1) and (len >= 1) and (pos + len - 1 <= size) then Exit;
  Str(pos, a);  Str(len, b);  Str(size, c);
  Fatal('reference modification (' + a + ':' + b + ') is outside a field of ' + c + ' characters', line);
end;

{ GO TO out of a PERFORMed paragraph leaves its entry behind. When the stack is full, the same PERFORM further down
  shows that everything from there on was left behind. }
procedure CB_PerfOver(line: LongInt);
var p, top: LongInt;
begin
  top := LongInt((PerfPtr - Int64(@PerfStack)) div 8) - 2;  p := 2;
  while p < top do begin
    if (PerfStack[p] = PerfStack[top]) and (PerfStack[p + 1] = PerfStack[top + 1]) then begin PerfPtr := Int64(@PerfStack[p]) + 16; Exit; end;
    p := p + 2;
  end;
  Fatal('PERFORM nested too deeply', line);
end;

{ --------------------------------------------- big decimal arithmetic ---- }
procedure DNorm(var a: TDec);
begin
  while (a.N > 0) and (a.D[a.N - 1] = 0) do Dec(a.N);
  if a.N = 0 then a.Neg := False;
end;

procedure DSet(var a: TDec; v: Int64; sc: LongInt);
var q: Int64;
begin
  a.Neg := v < 0;  a.Scale := sc;  a.N := 0;
  while v <> 0 do begin
    q := v div Base;
    a.D[a.N] := Abs(v - q * Base);
    Inc(a.N);  v := q;
  end;
end;

procedure DMulSmall(var a: TDec; m: LongInt);
var i: LongInt; c, t: Int64;
begin
  c := 0;
  for i := 0 to a.N - 1 do begin
    t := Int64(a.D[i]) * m + c;
    c := t div Base;
    a.D[i] := t - c * Base;
  end;
  if (c <> 0) and (a.N <= ML) then begin a.D[a.N] := c; Inc(a.N); end;
end;

function DDivSmall(var a: TDec; m: LongInt): LongInt;     { returns the remainder }
var i: LongInt; r, t, q: Int64;
begin
  r := 0;
  for i := a.N - 1 downto 0 do begin
    t := r * Base + a.D[i];
    q := t div m;
    a.D[i] := q;
    r := t - q * m;
  end;
  while (a.N > 0) and (a.D[a.N - 1] = 0) do Dec(a.N);
  DDivSmall := r;
end;

function DDigits(var a: TDec): LongInt;
var n: LongInt; t: LongInt;
begin
  if a.N = 0 then begin DDigits := 0; Exit; end;
  n := (a.N - 1) * 9;  t := a.D[a.N - 1];
  while t > 0 do begin Inc(n); t := t div 10; end;
  DDigits := n;
end;

procedure DUp(var a: TDec; k: LongInt);                   { a * 10^k, same value }
var w, i: LongInt;
begin
  a.Scale := a.Scale + k;
  if a.N = 0 then Exit;
  if k mod 9 > 0 then DMulSmall(a, P10[k mod 9]);
  w := k div 9;
  if w > 0 then begin
    if a.N + w > ML + 1 then w := ML + 1 - a.N;
    for i := a.N - 1 downto 0 do a.D[i + w] := a.D[i];
    for i := 0 to w - 1 do a.D[i] := 0;
    a.N := a.N + w;
  end;
end;

function DDown(var a: TDec; k: LongInt): LongInt;         { drop k digits; returns the first one dropped }
var w, i, r: LongInt;
begin
  a.Scale := a.Scale - k;
  DDown := 0;
  if (k <= 0) or (a.N = 0) then Exit;
  if k > DDigits(a) then begin a.N := 0; a.Neg := False; Exit; end;
  Dec(k);                                                  { keep one extra digit to look at }
  w := k div 9;
  if w > 0 then begin
    for i := w to a.N - 1 do a.D[i - w] := a.D[i];
    a.N := a.N - w;
  end;
  if k mod 9 > 0 then r := DDivSmall(a, P10[k mod 9]);
  DDown := DDivSmall(a, 10);
  if a.N = 0 then a.Neg := False;
end;

procedure DTrim(var a: TDec; maxd: LongInt);
var n, r: LongInt; g: Boolean;
begin
  n := DDigits(a);
  if n > maxd then begin g := a.Neg; r := DDown(a, n - maxd); a.Neg := g and (a.N > 0); end;
end;

function DCmpAbs(var a, b: TDec): LongInt;
var i: LongInt;
begin
  DCmpAbs := 0;
  if a.N <> b.N then begin if a.N > b.N then DCmpAbs := 1 else DCmpAbs := -1; Exit; end;
  for i := a.N - 1 downto 0 do
    if a.D[i] <> b.D[i] then begin
      if a.D[i] > b.D[i] then DCmpAbs := 1 else DCmpAbs := -1;
      Exit;
    end;
end;

procedure DAlign(var a, b: TDec);
begin
  if a.Scale < b.Scale then DUp(a, b.Scale - a.Scale)
  else if b.Scale < a.Scale then DUp(b, a.Scale - b.Scale);
end;

procedure DAdd(var a, b: TDec);                           { a := a + b, b may be changed }
var i, t, c, n: LongInt;
begin
  DTrim(a, 72);  DTrim(b, 72);
  DAlign(a, b);
  if a.Neg = b.Neg then begin
    n := a.N;  if b.N > n then n := b.N;
    c := 0;
    for i := 0 to n - 1 do begin
      t := c;
      if i < a.N then t := t + a.D[i];
      if i < b.N then t := t + b.D[i];
      if t >= Base then begin t := t - Base; c := 1; end else c := 0;
      a.D[i] := t;
    end;
    a.N := n;
    if c > 0 then begin a.D[n] := 1; Inc(a.N); end;
  end
  else if DCmpAbs(a, b) >= 0 then begin
    c := 0;
    for i := 0 to a.N - 1 do begin
      t := a.D[i] - c;
      if i < b.N then t := t - b.D[i];
      if t < 0 then begin t := t + Base; c := 1; end else c := 0;
      a.D[i] := t;
    end;
  end
  else begin
    c := 0;
    for i := 0 to b.N - 1 do begin
      t := b.D[i] - c;
      if i < a.N then t := t - a.D[i];
      if t < 0 then begin t := t + Base; c := 1; end else c := 0;
      a.D[i] := t;
    end;
    a.N := b.N;  a.Neg := b.Neg;
  end;
  DNorm(a);
end;

procedure DMul(var a, b: TDec);
var r: TDec; i, j: LongInt; c, t: Int64;
begin
  DTrim(a, 63);  DTrim(b, 63);
  r.Scale := a.Scale + b.Scale;  r.Neg := a.Neg <> b.Neg;
  r.N := a.N + b.N;
  for i := 0 to ML do r.D[i] := 0;
  for i := 0 to a.N - 1 do begin
    c := 0;
    for j := 0 to b.N - 1 do begin
      t := Int64(a.D[i]) * b.D[j] + r.D[i + j] + c;
      c := t div Base;
      r.D[i + j] := t - c * Base;
    end;
    j := i + b.N;
    if c > 0 then r.D[j] := c;
  end;
  if (a.N = 0) or (b.N = 0) then r.N := 0;
  DNorm(r);
  a := r;
end;

procedure DQuot(var a, b, q: TDec);                       { integer quotient of the digits; a becomes the remainder }
var n, m, j, i, f: LongInt; qh, rh, t, c, br: Int64; u: array[0..ML + 1] of LongInt;
begin
  q.N := 0;  q.Neg := a.Neg <> b.Neg;  q.Scale := 0;
  if DCmpAbs(a, b) < 0 then begin q.Neg := False; Exit; end;
  if b.N = 1 then begin
    q := a;  q.Neg := a.Neg <> b.Neg;
    i := DDivSmall(q, b.D[0]);
    a.N := 0;  if i > 0 then begin a.N := 1; a.D[0] := i; end else a.Neg := False;
    Exit;
  end;
  f := Base div (b.D[b.N - 1] + 1);
  n := b.N;  m := a.N - n;
  u[a.N] := 0;  c := 0;
  for i := 0 to a.N - 1 do begin t := Int64(a.D[i]) * f + c; c := t div Base; u[i] := t - c * Base; end;
  u[a.N] := c;
  c := 0;
  for i := 0 to n - 1 do begin t := Int64(b.D[i]) * f + c; c := t div Base; b.D[i] := t - c * Base; end;
  for j := m downto 0 do begin
    t := Int64(u[j + n]) * Base + u[j + n - 1];
    qh := t div b.D[n - 1];  rh := t - qh * b.D[n - 1];
    while (qh >= Base) or (qh * b.D[n - 2] > rh * Base + u[j + n - 2]) do begin
      Dec(qh);  rh := rh + b.D[n - 1];
      if rh >= Base then Break;
    end;
    br := 0;  c := 0;
    for i := 0 to n - 1 do begin
      c := c + qh * b.D[i];
      t := u[i + j] - c mod Base - br;
      c := c div Base;
      if t < 0 then begin t := t + Base; br := 1; end else br := 0;
      u[i + j] := t;
    end;
    t := u[j + n] - c - br;
    if t < 0 then begin
      u[j + n] := t + Base;
      Dec(qh);  c := 0;
      for i := 0 to n - 1 do begin
        t := Int64(u[i + j]) + b.D[i] + c;
        if t >= Base then begin t := t - Base; c := 1; end else c := 0;
        u[i + j] := t;
      end;
      u[j + n] := (Int64(u[j + n]) + c) mod Base;
    end
    else u[j + n] := t;
    q.D[j] := qh;
  end;
  q.N := m + 1;
  DNorm(q);
  for i := 0 to n - 1 do a.D[i] := u[i];
  a.N := n;
  while (a.N > 0) and (a.D[a.N - 1] = 0) do Dec(a.N);
  if a.N > 0 then i := DDivSmall(a, f);
  if a.N = 0 then a.Neg := False;
end;

function DToDouble(var a: TDec): Double;
var n, e: LongInt; m: Int64; t: TDec; i: LongInt; r: Double;
begin
  if a.N = 0 then begin DToDouble := 0; Exit; end;
  t := a;  DTrim(t, 18);
  m := 0;
  for i := t.N - 1 downto 0 do m := m * Base + t.D[i];
  e := -t.Scale;
  if (e > 300) then RunError(205);
  r := _FromDec(m, e);
  if a.Neg then r := -r;
  DToDouble := r;
end;

procedure DFromDouble(var a: TDec; x: Double);
var e: LongInt; neg: Boolean; m: Int64; lg: Double; r: LongInt; t: TDec;
begin
  neg := x < 0;  x := Abs(x);
  if x = 0 then begin DSet(a, 0, 0); Exit; end;
  lg := _Log10(x);  e := _Trunc64(lg);  if lg < e then Dec(e);
  m := _Scale(x, 14 - e);                                 { try 15 digits; use 17 if they do not give x back }
  DSet(t, m, 14 - e);
  if DToDouble(t) <> x then begin m := _Scale(x, 16 - e); DSet(t, m, 16 - e); end;
  a := t;
  while (a.Scale > 0) and (a.N > 0) and (a.D[0] mod 10 = 0) do begin r := DDivSmall(a, 10); Dec(a.Scale); end;
  if a.Scale < 0 then DUp(a, -a.Scale);
  a.Neg := neg;
end;

{ ------------------------------------------- digits in and out of fields ---- }
procedure DigClear(var g: TDig; n, sc: LongInt);
begin g.N := n; g.Scale := sc; g.Neg := False; _Fill(@g.C, n, 0); end;

procedure DigFromInt(var g: TDig; v: Int64; sc: LongInt);
var t: array[0..20] of Byte; n, i: LongInt; q: Int64;
begin
  g.Neg := v < 0;  n := 0;
  repeat q := v div 10; t[n] := Abs(v - q * 10); Inc(n); v := q; until v = 0;
  g.N := n;  g.Scale := sc;
  for i := 0 to n - 1 do g.C[i] := t[n - 1 - i];
end;

{ text such as " -12.50 " or "$1,234.56CR" }
procedure DigFromText(var g: TDig; p: PB; len: LongInt);
var i: LongInt; c: Char; pt: Boolean;
begin
  g.N := 0;  g.Scale := 0;  g.Neg := False;  pt := False;
  for i := 0 to len - 1 do begin
    c := Chr(p^[i]);
    if (c >= '0') and (c <= '9') then begin
      if g.N < 76 then begin g.C[g.N] := Ord(c) - 48; Inc(g.N); if pt then Inc(g.Scale); end;
    end
    else if c = DecPt then pt := True
    else if c = '-' then g.Neg := True
    else if ((c = 'C') or (c = 'D')) and (i < len - 1) then
      if (p^[i + 1] = 82) or (p^[i + 1] = 66) then g.Neg := True;
  end;
  if g.N = 0 then begin g.N := 1; g.C[0] := 0; end;
end;

procedure DigFromDec(var g: TDig; var a: TDec);
var i, j, n, v: LongInt;
begin
  g.Neg := a.Neg;  g.Scale := a.Scale;
  if a.N = 0 then begin g.N := 1; g.C[0] := 0; Exit; end;
  n := a.N * 9;  g.N := n;
  for i := 0 to a.N - 1 do begin
    v := a.D[i];
    for j := 1 to 9 do begin Dec(n); g.C[n] := v mod 10; v := v div 10; end;
  end;
end;

function GetBin(p: Pointer; size: LongInt; signed: Boolean): Int64;
begin
  case size of
    1: if signed then GetBin := PShort(p)^ else GetBin := PB(p)^[0];
    2: if signed then GetBin := PInt(p)^ else GetBin := PInt(p)^ and $FFFF;
    4: if signed then GetBin := PLong(p)^ else GetBin := PLong(p)^ and $0FFFFFFFF;
  else GetBin := PI64(p)^;
  end;
end;

{ one byte of a zoned number: digit, and whether it carries a minus sign }
function Zone(b: Byte; var neg: Boolean): LongInt;
begin
  Zone := 0;
  if (b >= 48) and (b <= 57) then Zone := b - 48
  else if (b >= 112) and (b <= 121) then begin Zone := b - 112; neg := True; end      { p..y }
  else if (b >= 65) and (b <= 73) then Zone := b - 64                                  { A..I }
  else if (b >= 74) and (b <= 82) then begin Zone := b - 73; neg := True; end         { J..R }
  else if b = 125 then neg := True;                                                    { closing brace }
end;

procedure GetDig(p: PB; len: LongInt; d: PDesc; var g: TDig);
var i, n, k, b: LongInt; t: TDec; ng: Boolean;
begin
  case d^.Kind of
    kDisp: begin
      n := len;  k := 0;  g.Neg := False;  g.Scale := d^.Scale;
      if d^.Flags and fSep <> 0 then begin
        Dec(n);
        if d^.Flags and fLead <> 0 then begin g.Neg := p^[0] = 45; k := 1; end else g.Neg := p^[n] = 45;
        ng := False;
        for i := 0 to n - 1 do g.C[i] := Zone(p^[i + k], ng);
      end
      else for i := 0 to n - 1 do begin
        b := p^[i];
        if (b >= 48) and (b <= 57) then g.C[i] := b - 48 else g.C[i] := Zone(b, g.Neg);
      end;
      g.N := n;
      if d^.Flags and fSign = 0 then g.Neg := False;
    end;
    kBin: DigFromInt(g, GetBin(p, d^.Size, d^.Flags and fSign <> 0), d^.Scale);
    kPack: begin
      n := d^.Size * 2 - 1;  g.N := n;  g.Scale := d^.Scale;
      for i := 0 to n - 1 do begin
        b := p^[i shr 1];
        if Odd(i) then b := b and 15 else b := b shr 4;
        if b > 9 then b := 0;
        g.C[i] := b;
      end;
      b := p^[d^.Size - 1] and 15;
      g.Neg := (b = 13) or (b = 11);
    end;
    kFlt: begin DFromDouble(t, PSingle(p)^); DTrim(t, 8); DigFromDec(g, t); end;
    kDbl: begin DFromDouble(t, PDouble(p)^); DigFromDec(g, t); end;
  else DigFromText(g, p, len);
  end;
end;

{ value of digit position k, where 0 is the units digit, 1 the tens, -1 the tenths }
function DigAt(var g: TDig; k: LongInt): LongInt;
var i: LongInt;
begin
  i := g.N - 1 - g.Scale - k;
  if (i < 0) or (i >= g.N) then DigAt := 0 else DigAt := g.C[i];
end;

procedure Edit(p: PB; d: PDesc; var g: TDig); forward;

procedure PutDig(p: PB; d: PDesc; var g: TDig);           { aligns on the decimal point }
var i, n, k, hi, v, sgn: LongInt; z: Int64; t: TDec; nz: Boolean;
begin
  n := d^.Digits;
  case d^.Kind of
    kDisp: begin
      k := 0;  hi := n - 1 - d^.Scale;  nz := False;
      if d^.Flags and (fSep or fLead) = fSep or fLead then k := 1;
      for i := 0 to n - 1 do begin v := DigAt(g, hi - i); if v <> 0 then nz := True; p^[i + k] := v + 48; end;
      if d^.Flags and fSign <> 0 then begin
        if d^.Flags and fSep <> 0 then begin
          if g.Neg and nz then sgn := 45 else sgn := 43;
          if k = 1 then p^[0] := sgn else p^[n] := sgn;
        end
        else if g.Neg and nz then
          if d^.Flags and fLead <> 0 then p^[0] := p^[0] + 64 else p^[n - 1] := p^[n - 1] + 64;
      end;
    end;
    kBin: begin
      z := 0;  hi := n - 1 - d^.Scale;
      if d^.Flags and fNative <> 0 then begin n := 18; hi := 17 - d^.Scale; end;
      for i := 0 to n - 1 do z := z * 10 + DigAt(g, hi - i);
      if g.Neg then if d^.Flags and fSign <> 0 then z := -z;
      case d^.Size of
        1: p^[0] := z and 255;
        2: PInt(p)^ := Integer(z);
        4: PLong(p)^ := LongInt(z);
      else PI64(p)^ := z;
      end;
    end;
    kPack: begin
      k := d^.Size * 2 - 1;  hi := k - 1 - d^.Scale;  nz := False;
      for i := 0 to d^.Size - 1 do p^[i] := 0;
      for i := 0 to k - 1 do begin
        if i >= k - n then v := DigAt(g, hi - i) else v := 0;
        if v <> 0 then nz := True;
        if Odd(i) then p^[i shr 1] := p^[i shr 1] or v else p^[i shr 1] := v shl 4;
      end;
      if d^.Flags and fSign = 0 then v := 15 else if g.Neg and nz then v := 13 else v := 12;
      p^[d^.Size - 1] := p^[d^.Size - 1] or v;
    end;
    kFlt, kDbl: begin
      t.N := 0;  t.Scale := 0;
      for i := 0 to g.N - 1 do begin
        DMulSmall(t, 10);
        if g.C[i] > 0 then if t.N = 0 then begin t.N := 1; t.D[0] := g.C[i]; end else t.D[0] := t.D[0] + g.C[i];
      end;
      t.Neg := g.Neg;  t.Scale := g.Scale;
      if d^.Kind = kFlt then PSingle(p)^ := DToDouble(t) else PDouble(p)^ := DToDouble(t);
    end;
    kNumEd: Edit(p, d, g);
  end;
end;

{ --------------------------------------------------- numeric editing ---- }
procedure Edit;
var
  i, n, k, pos, lastBlank, intD, decD, v: LongInt;
  c, fillc, fl: Char;
  sig, neg, zero, any9, started, seenPt, star: Boolean;
  out: array[0..255] of Byte;
  fcount: LongInt;

  function CountFloat(ch: Char): LongInt;
  var q, m: LongInt;
  begin
    m := 0;
    for q := 0 to d^.PicLen - 1 do if Chr(d^.Pic^[q]) = ch then Inc(m);
    CountFloat := m;
  end;

begin
  n := d^.PicLen;  fl := #0;  any9 := False;  star := False;  intD := 0;  decD := 0;  seenPt := False;
  if CountFloat(CurSym) > 1 then fl := CurSym
  else if CountFloat('+') > 1 then fl := '+'
  else if CountFloat('-') > 1 then fl := '-';
  fcount := 0;
  for i := 0 to n - 1 do begin
    c := Chr(d^.Pic^[i]);
    if c = '9' then any9 := True;
    if c = '*' then star := True;
    if (c = DecPt) or (c = 'V') then seenPt := True
    else if (c = '9') or (c = 'Z') or (c = '*') or ((c = fl) and (fl <> #0) and (fcount > 0)) then
      if seenPt then Inc(decD) else Inc(intD);
    if c = fl then Inc(fcount);
  end;
  { leading P positions shift the scale }
  pos := intD - 1;
  if d^.Scale < 0 then pos := pos - d^.Scale;
  if (d^.Scale > 0) and not seenPt then pos := intD - 1 - d^.Scale;
  zero := True;
  for i := 0 to intD + decD - 1 do if DigAt(g, pos - i) <> 0 then zero := False;
  neg := g.Neg and not zero;
  if zero and ((d^.Flags and fBlankZ <> 0) or (not any9 and not star and (intD + decD > 0))) then begin
    _Fill(p, d^.Size, 32);  Exit;
  end;
  sig := False;  started := False;  fillc := ' ';  if star then fillc := '*';
  lastBlank := -1;  k := 0;  fcount := 0;  seenPt := False;
  i := 0;
  while i < n do begin
    c := Chr(d^.Pic^[i]);
    if c = 'V' then begin seenPt := True; if not (zero and not any9) then sig := True; end
    else if c = 'P' then
    else if (c = fl) and (fl <> #0) then begin
      started := True;
      if fcount = 0 then begin out[k] := 32; lastBlank := k; end
      else begin
        v := DigAt(g, pos);  Dec(pos);
        if v <> 0 then sig := True;
        if sig then out[k] := v + 48 else begin out[k] := 32; lastBlank := k; end;
      end;
      Inc(fcount);  Inc(k);
    end
    else if (c = 'Z') or (c = '*') then begin
      started := True;
      v := DigAt(g, pos);  Dec(pos);
      if v <> 0 then sig := True;
      if sig then out[k] := v + 48 else out[k] := Ord(fillc);
      Inc(k);
    end
    else if c = '9' then begin
      sig := True;
      out[k] := DigAt(g, pos) + 48;  Dec(pos);  Inc(k);
    end
    else if c = DecPt then begin
      seenPt := True;
      if zero and not any9 and star then out[k] := Ord(c)
      else begin out[k] := Ord(c); sig := True; end;
      Inc(k);
    end
    else if (c = ',') or (c = '.') or (c = 'B') or (c = '0') or (c = '/') then begin
      if started and not sig then begin
        out[k] := Ord(fillc);
        if fl <> #0 then lastBlank := k;
      end
      else if c = 'B' then out[k] := 32 else out[k] := Ord(c);
      Inc(k);
    end
    else if (c = '+') or (c = '-') then begin
      if neg then out[k] := 45 else if c = '+' then out[k] := 43 else out[k] := 32;
      Inc(k);
    end
    else if (c = 'C') or (c = 'D') then begin
      if neg then begin out[k] := Ord(c); out[k + 1] := d^.Pic^[i + 1]; end
      else begin out[k] := 32; out[k + 1] := 32; end;
      k := k + 2;  Inc(i);
    end
    else begin out[k] := Ord(c); Inc(k); end;              { a fixed currency sign }
    Inc(i);
  end;
  if (fl <> #0) and (lastBlank >= 0) then
    if fl = '+' then begin if neg then out[lastBlank] := 45 else out[lastBlank] := 43; end
    else if fl = '-' then begin if neg then out[lastBlank] := 45; end
    else out[lastBlank] := Ord(fl);
  _Move(@out, p, d^.Size);
end;

{ -------------------------------------------------------------- MOVE ---- }
procedure CopyPad(s: PB; sl: LongInt; d: PB; dl: LongInt; just: Boolean);
begin
  if sl >= dl then begin
    if just then _Move(At(s, sl - dl), d, dl) else _Move(s, d, dl);
  end
  else if just then begin _Move(s, At(d, dl - sl), sl); _Fill(d, dl - sl, 32); end
  else begin _Move(s, d, sl); _Fill(At(d, sl), dl - sl, 32); end;
end;

procedure CB_MoveStr(s: PB; sl: LongInt; d: PB; dl: LongInt);
begin CopyPad(s, sl, d, dl, False); end;

procedure AlEdit(s: PB; sl: LongInt; d: PB; dd: PDesc);
var i, k: LongInt; c: Char;
begin
  k := 0;
  for i := 0 to dd^.PicLen - 1 do begin
    c := Chr(dd^.Pic^[i]);
    if c = 'B' then d^[i] := 32
    else if (c = '0') or (c = '/') then d^[i] := Ord(c)
    else begin
      if k < sl then d^[i] := s^[k] else d^[i] := 32;
      Inc(k);
    end;
  end;
end;

{ the digits of a number as text, without sign or point }
function NumText(s: PB; sl: LongInt; sd: PDesc; var g: TDig): LongInt;
var i, n, k: LongInt; t: TDig;
begin
  GetDig(s, sl, sd, t);
  n := sd^.Digits;
  if (sd^.Kind = kFlt) or (sd^.Kind = kDbl) then n := t.N;
  if sd^.Scale < 0 then k := n - 1 - sd^.Scale else k := n - 1 - sd^.Scale;
  if sd^.Scale < 0 then n := n - sd^.Scale;
  for i := 0 to n - 1 do g.C[i] := DigAt(t, k - i) + 48;
  NumText := n;
end;

procedure CB_Move(s: PB; sl: LongInt; sd: PDesc; d: PB; dl: LongInt; dd: PDesc);
var g: TDig; n: LongInt; sk, dk: Byte; tmp: Pointer;
begin
  sk := sd^.Kind;  dk := dd^.Kind;
  if (sk = kGroup) or (dk = kGroup) then CopyPad(s, sl, d, dl, False)
  else if (sk = kAlnum) or (sk = kAlEd) or ((sk = kNumEd) and ((dk = kAlnum) or (dk = kAlEd))) then
    case dk of
      kAlnum: CopyPad(s, sl, d, dl, dd^.Flags and fJust <> 0);
      kAlEd: AlEdit(s, sl, d, dd);
    else begin DigFromText(g, s, sl); PutDig(d, dd, g); end;
    end
  else if (dk = kAlnum) or (dk = kAlEd) then begin
    n := NumText(s, sl, sd, g);
    if dk = kAlnum then CopyPad(@g.C, n, d, dl, dd^.Flags and fJust <> 0) else AlEdit(@g.C, n, d, dd);
  end
  else begin GetDig(s, sl, sd, g); PutDig(d, dd, g); end;
end;

procedure CB_Fill(p: PB; n: LongInt; c: Byte);
begin _Fill(p, n, c); end;

procedure CB_FillAll(p: PB; n: LongInt; lit: PB; ll: LongInt);
var i: LongInt;
begin for i := 0 to n - 1 do p^[i] := lit^[i mod ll]; end;

{ ------------------------------------------------- integer fast paths ---- }
function CB_GetInt(p: PB; d: PDesc): Int64;               { the digits as an integer, scale ignored }
var i, b: LongInt; v: Int64; g: TDig; neg: Boolean;
begin
  if d^.Kind = kBin then CB_GetInt := GetBin(p, d^.Size, d^.Flags and fSign <> 0)
  else if (d^.Kind = kDisp) and (d^.Flags and fSep = 0) then begin
    v := 0;  neg := False;
    for i := 0 to d^.Size - 1 do begin
      b := p^[i];
      if (b >= 48) and (b <= 57) then v := v * 10 + b - 48 else v := v * 10 + Zone(b, neg);
    end;
    if neg and (d^.Flags and fSign <> 0) then v := -v;
    CB_GetInt := v;
  end
  else begin
    GetDig(p, d^.Size, d, g);  v := 0;
    for i := 0 to g.N - 1 do v := v * 10 + g.C[i];
    if g.Neg then v := -v;
    CB_GetInt := v;
  end;
end;

function DStore(var a: TDec; p: PB; d: PDesc; opt: LongInt): Boolean;  { True: size error }
var g: TDig; r, maxd: LongInt; neg, over: Boolean; lim: TDec;
begin
  DStore := False;
  if (d^.Kind = kFlt) or (d^.Kind = kDbl) then begin
    if d^.Kind = kFlt then PSingle(p)^ := DToDouble(a) else PDouble(p)^ := DToDouble(a);
    Exit;
  end;
  neg := a.Neg;
  if a.Scale > d^.Scale then begin
    r := DDown(a, a.Scale - d^.Scale);
    if (opt and oRound <> 0) and (r >= 5) then begin
      if a.N = 0 then begin a.N := 1; a.D[0] := 1; end
      else begin DSet(lim, 1, a.Scale); lim.Neg := a.Neg; DAdd(a, lim); end;
      a.Neg := neg;
    end;
  end
  else if a.Scale < d^.Scale then DUp(a, d^.Scale - a.Scale);
  maxd := d^.Digits;
  over := DDigits(a) > maxd;
  if (d^.Kind = kBin) and (d^.Flags and fNative <> 0) then begin
    if d^.Flags and fSign <> 0 then
      case d^.Size of 1: DSet(lim, 127, 0); 2: DSet(lim, 32767, 0); 4: DSet(lim, 2147483647, 0); else DSet(lim, 9223372036854775807, 0); end
    else
      case d^.Size of 1: DSet(lim, 255, 0); 2: DSet(lim, 65535, 0); 4: DSet(lim, 4294967295, 0); else DSet(lim, 9223372036854775807, 0); end;
    over := DCmpAbs(a, lim) > 0;
  end;
  if over then
    if opt and oSize <> 0 then begin DStore := True; Exit; end;
  DigFromDec(g, a);
  g.Neg := neg and (a.N > 0);
  PutDig(p, d, g);
end;

function CB_PutInt(v: Int64; sc: LongInt; p: PB; d: PDesc; opt: LongInt): Boolean;
var a: TDec; i, n: LongInt; neg: Boolean; q: Int64;
begin
  if (sc = d^.Scale) and ((d^.Kind = kDisp) or (d^.Kind = kBin)) and (d^.Flags and (fSep or fNative or fLead) = 0) and (d^.Digits <= 18) then begin
    CB_PutInt := False;
    neg := v < 0;
    if d^.Digits < 18 then
      if (v >= P10[d^.Digits]) or (v <= -P10[d^.Digits]) then begin
        if opt and oSize <> 0 then begin CB_PutInt := True; Exit; end;
        v := v mod P10[d^.Digits];
      end;
    if neg and (d^.Flags and fSign = 0) then v := -v;
    if d^.Kind = kBin then
      case d^.Size of 1: p^[0] := v and 255; 2: PInt(p)^ := Integer(v); 4: PLong(p)^ := LongInt(v); else PI64(p)^ := v; end
    else begin
      neg := v < 0;  n := d^.Size;
      for i := n - 1 downto 0 do begin q := v div 10; p^[i] := 48 + Abs(v - q * 10); v := q; end;
      if neg then p^[n - 1] := p^[n - 1] + 64;
    end;
    Exit;
  end;
  DSet(a, v, sc);
  CB_PutInt := DStore(a, p, d, opt);
end;

{ ------------------------------------------- the general decimal stack ---- }
procedure Push;
begin
  if SP >= 2099 then Fatal('too many values for one FUNCTION', 0);
  Inc(SP);
end;
procedure CB_DReset;
begin SP := 0; end;
procedure CB_DPush(p: PB; len: LongInt; d: PDesc);
var g: TDig; i, k, v: LongInt;
begin
  Push;
  if d^.Kind = kBin then begin DSet(DS[SP], GetBin(p, d^.Size, d^.Flags and fSign <> 0), d^.Scale); Exit; end;
  if d^.Kind = kDbl then begin DFromDouble(DS[SP], PDouble(p)^); Exit; end;
  GetDig(p, len, d, g);
  with DS[SP] do begin
    Neg := g.Neg;  Scale := g.Scale;  N := 0;  i := g.N;
    while i > 0 do begin
      v := 0;  k := i - 9;  if k < 0 then k := 0;
      while k < i do begin v := v * 10 + g.C[k]; Inc(k); end;
      D[N] := v;  Inc(N);  i := i - 9;
    end;
  end;
  DNorm(DS[SP]);
  if DS[SP].Scale < 0 then DUp(DS[SP], -DS[SP].Scale);
end;
procedure CB_DInt(v: Int64; sc: LongInt);
begin Push; DSet(DS[SP], v, sc); if sc < 0 then DUp(DS[SP], -sc); end;
procedure CB_DAdd;
begin DAdd(DS[SP - 1], DS[SP]); Dec(SP); end;
procedure CB_DNeg;
begin with DS[SP] do if N > 0 then Neg := not Neg; end;
procedure CB_DSub;
begin CB_DNeg; CB_DAdd; end;
procedure CB_DMul;
begin DMul(DS[SP - 1], DS[SP]); Dec(SP); end;

var DivZero: Boolean;
procedure CB_DDiv;
var q: TDec; k: LongInt;
begin
  if DS[SP].N = 0 then begin DivZero := True; Dec(SP); DS[SP].N := 0; DS[SP].Neg := False; Exit; end;
  DTrim(DS[SP], 60);  DTrim(DS[SP - 1], 60);
  k := 42 + DDigits(DS[SP]) - DDigits(DS[SP - 1]);
  if k < 0 then k := 0;
  if DS[SP - 1].Scale + k < DS[SP].Scale then k := DS[SP].Scale - DS[SP - 1].Scale;
  DUp(DS[SP - 1], k);
  k := DS[SP - 1].Scale - DS[SP].Scale;
  DQuot(DS[SP - 1], DS[SP], q);
  q.Scale := k;
  Dec(SP);
  DS[SP] := q;
end;
procedure CB_DPow;
var e: LongInt; b, r: TDec; x, y: Double; i: LongInt; neg: Boolean;
begin
  if DS[SP].N = 0 then begin Dec(SP); DSet(DS[SP], 1, 0); Exit; end;
  r := DS[SP];
  if r.Scale > 0 then begin
    i := DDown(r, r.Scale);
    b := DS[SP];
    DUp(r, b.Scale);
    if DCmpAbs(r, b) = 0 then i := DDown(r, r.Scale) else r.N := 99;
  end;
  if r.N = 1 then begin
    e := r.D[0];  neg := DS[SP].Neg;  Dec(SP);
    b := DS[SP];  DSet(r, 1, 0);
    while e > 0 do begin
      if Odd(e) then DMul(r, b);
      e := e shr 1;
      if e > 0 then begin DS[SP + 1] := b; DMul(b, DS[SP + 1]); end;
    end;
    DS[SP] := r;
    if neg then begin DS[SP + 1] := r; DSet(DS[SP], 1, 0); Inc(SP); CB_DDiv; end;
    Exit;
  end;
  y := DToDouble(DS[SP]);  Dec(SP);  x := DToDouble(DS[SP]);
  if x <= 0 then begin if x < 0 then DivZero := True; DSet(DS[SP], 0, 0); end
  else DFromDouble(DS[SP], Exp(Ln(x) * y));
end;
function CB_DStore(p: PB; d: PDesc; opt: LongInt): Boolean;   { keeps the value on the stack }
var t: TDec;
begin
  if DivZero then begin CB_DStore := True; if opt and oSize = 0 then CB_DStore := False; Exit; end;
  t := DS[SP];
  CB_DStore := DStore(t, p, d, opt);
end;
procedure CB_DDrop;
begin Dec(SP); DivZero := False; end;
function CB_DZero: Boolean;
begin CB_DZero := DivZero; end;
function CB_DCmp: LongInt;
var a: LongInt;
begin
  if DS[SP - 1].Neg <> DS[SP].Neg then begin if DS[SP].Neg then CB_DCmp := 1 else CB_DCmp := -1; end
  else begin
    DAlign(DS[SP - 1], DS[SP]);
    a := DCmpAbs(DS[SP - 1], DS[SP]);
    if DS[SP].Neg then a := -a;
    CB_DCmp := a;
  end;
  SP := SP - 2;  DivZero := False;
end;
function CB_DToInt: Int64;                                { pops, truncating }
var v: Int64; i: LongInt; g: Boolean;
begin
  g := DS[SP].Neg;
  if DS[SP].Scale > 0 then i := DDown(DS[SP], DS[SP].Scale);
  v := 0;
  for i := DS[SP].N - 1 downto 0 do if i < 2 then v := v * Base + DS[SP].D[i] else if i = 2 then v := DS[SP].D[2] mod 9;
  if g then v := -v;
  Dec(SP);  CB_DToInt := v;
end;

{ ------------------------------------------------------- comparison ---- }
function CB_CmpStr(a: PB; al: LongInt; b: PB; bl: LongInt): LongInt;
var i, n, x, y: LongInt;
begin
  CB_CmpStr := 0;
  n := al;  if bl > n then n := bl;
  for i := 0 to n - 1 do begin
    if i < al then x := a^[i] else x := 32;
    if i < bl then y := b^[i] else y := 32;
    if x <> y then begin CB_CmpStr := x - y; Exit; end;
  end;
end;
function CB_CmpFill(a: PB; al: LongInt; lit: PB; ll: LongInt): LongInt;   { compare with a repeated literal }
var i, v: LongInt;
begin
  CB_CmpFill := 0;
  for i := 0 to al - 1 do begin
    v := a^[i] - lit^[i mod ll];
    if v <> 0 then begin CB_CmpFill := v; Exit; end;
  end;
end;
function IsNum(k: Byte): Boolean;
begin IsNum := (k >= kDisp) and (k <= kDbl); end;
function CB_Cmp(a: PB; al: LongInt; ad: PDesc; b: PB; bl: LongInt; bd: PDesc): LongInt;
var ga, gb: TDig; an, bn: Boolean;
begin
  an := IsNum(ad^.Kind);  bn := IsNum(bd^.Kind);
  if an and bn then begin CB_DPush(a, al, ad); CB_DPush(b, bl, bd); CB_Cmp := CB_DCmp; Exit; end;
  if an and (bd^.Kind <> kGroup) then begin al := NumText(a, al, ad, ga); a := @ga.C; end;
  if bn and (ad^.Kind <> kGroup) then begin bl := NumText(b, bl, bd, gb); b := @gb.C; end;
  CB_Cmp := CB_CmpStr(a, al, b, bl);
end;

function CB_IsNumeric(p: PB; n: LongInt; d: PDesc): Boolean;
var i, b, lo, hi: LongInt;
begin
  CB_IsNumeric := False;
  case d^.Kind of
    kBin, kFlt, kDbl: ;
    kPack: begin
      for i := 0 to n - 1 do begin
        b := p^[i];
        if b shr 4 > 9 then Exit;
        if i < n - 1 then begin if b and 15 > 9 then Exit; end
        else if b and 15 < 10 then Exit;
      end;
    end;
    kDisp: begin
      lo := 0;  hi := n - 1;
      if d^.Flags and fSep <> 0 then
        if d^.Flags and fLead <> 0 then begin if (p^[0] <> 43) and (p^[0] <> 45) then Exit; lo := 1; end
        else begin if (p^[hi] <> 43) and (p^[hi] <> 45) then Exit; Dec(hi); end;
      for i := lo to hi do begin
        b := p^[i];
        if (b < 48) or (b > 57) then begin
          if (d^.Flags and fSign = 0) or (d^.Flags and fSep <> 0) then Exit;
          if (d^.Flags and fLead <> 0) and (i <> 0) then Exit;
          if (d^.Flags and fLead = 0) and (i <> hi) then Exit;
          if (b < 112) or (b > 121) then Exit;
        end;
      end;
    end;
  else
    for i := 0 to n - 1 do if (p^[i] < 48) or (p^[i] > 57) then Exit;
  end;
  CB_IsNumeric := True;
end;
function CB_InClass(p: PB; n: LongInt; c: PB; cn: LongInt): Boolean;    { every character is one of c }
var i, k: LongInt;
begin
  CB_InClass := False;
  for i := 0 to n - 1 do begin
    k := 0;  while (k < cn) and (c^[k] <> p^[i]) do Inc(k);
    if k = cn then Exit;
  end;
  CB_InClass := True;
end;
function CB_IsAlpha(p: PB; n, mode: LongInt): Boolean;    { 0 alphabetic, 1 upper, 2 lower }
var i, b: LongInt; ok: Boolean;
begin
  CB_IsAlpha := False;
  for i := 0 to n - 1 do begin
    b := p^[i];  ok := b = 32;
    if (mode <> 2) and (b >= 65) and (b <= 90) then ok := True;
    if (mode <> 1) and (b >= 97) and (b <= 122) then ok := True;
    if not ok then Exit;
  end;
  CB_IsAlpha := True;
end;

{ ------------------------------------------------ DISPLAY and ACCEPT ---- }
procedure DispNum(p: PB; n: LongInt; d: PDesc);
var g: TDig; i, k, dg, sc: LongInt; c: string;
begin
  GetDig(p, n, d, g);
  dg := d^.Digits;  sc := d^.Scale;
  if (d^.Kind = kFlt) or (d^.Kind = kDbl) then begin
    if g.Neg then Say('-');
    i := 0;  while (i < g.N - 1 - g.Scale) and (g.C[i] = 0) do Inc(i);
    k := g.N - 1 - g.Scale;
    if k < 0 then Say('0');
    while i <= k do begin Say(Chr(g.C[i] + 48)); Inc(i); end;
    if g.Scale > 0 then begin
      Say(DecPt);
      for i := g.Scale - 1 downto 0 do Say(Chr(DigAt(g, i - g.Scale) + 48));
    end;
    Exit;
  end;
  if d^.Flags and fNative <> 0 then
    case d^.Size of 1: dg := 3; 2: dg := 5; 4: dg := 10; else if d^.Flags and fSign <> 0 then dg := 19 else dg := 20; end;
  c := '';
  k := dg - 1 - sc;
  if sc < 0 then dg := dg - sc;
  if (sc > dg) then begin dg := sc; k := -1; end;
  for i := 0 to dg - 1 do begin
    if (sc > 0) and (k - i = -1) then c := c + DecPt;
    c := c + Chr(DigAt(g, k - i) + 48);
  end;
  if d^.Flags and fSign <> 0 then
    if (d^.Flags and fSep <> 0) and (d^.Flags and fLead = 0) then begin if g.Neg then c := c + '-' else c := c + '+'; end
    else if g.Neg then c := '-' + c else c := '+' + c;
  Say(c);
end;
procedure CB_Display(p: PB; n: LongInt; d: PDesc);
begin if IsNum(d^.Kind) then DispNum(p, n, d) else _PutBuf(Output, p, n); end;
procedure CB_DispLn;
begin _WLn(Output); _WEnd(Output); end;
procedure CB_DispEnd;
begin _WEnd(Output); end;

var LineBuf: array[0..8191] of Byte;  LineLen: LongInt;
procedure ReadLine;
var c: Char;
begin
  LineLen := 0;
  while _Fill4(Input) do begin
    c := _RChar(Input);
    if c = #10 then Break;
    if c = #13 then begin if _Peek(Input) = #10 then c := _RChar(Input); Break; end;
    if LineLen < 8192 then begin LineBuf[LineLen] := Ord(c); Inc(LineLen); end;
  end;
end;
procedure CB_Accept(p: PB; n: LongInt; d: PDesc);
var s: TDesc;
begin
  _Flush(Output);
  ReadLine;
  s.Kind := kAlnum;  s.Flags := 0;
  CB_Move(@LineBuf, LineLen, @s, p, n, d);
end;
type TTime = array[0..7] of Word;
procedure Put2(p: PB; at, v: LongInt);
begin p^[at] := 48 + v div 10 mod 10; p^[at + 1] := 48 + v mod 10; end;
function DayOfYear(y, m, d: LongInt): LongInt;
const Before: array[1..12] of Integer = (0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334);
var n: LongInt;
begin
  n := Before[m] + d;
  if (m > 2) and (y mod 4 = 0) and ((y mod 100 <> 0) or (y mod 400 = 0)) then Inc(n);
  DayOfYear := n;
end;
procedure CB_AcceptFrom(what: LongInt; p: PB; n: LongInt; d: PDesc);
var t: TTime; b: array[0..31] of Byte; len, v: LongInt; s: TDesc; q: string;
begin
  GetLocalTime(@t);  len := 0;
  case what of
    0: begin Put2(@b, 0, t[0] mod 100); Put2(@b, 2, t[1]); Put2(@b, 4, t[3]); len := 6; end;              { DATE }
    1: begin Put2(@b, 0, t[0] div 100); Put2(@b, 2, t[0] mod 100); Put2(@b, 4, t[1]); Put2(@b, 6, t[3]); len := 8; end;
    2, 3: begin                                                                                            { DAY }
      v := DayOfYear(t[0], t[1], t[3]);  len := 0;
      if what = 3 then begin Put2(@b, 0, t[0] div 100); len := 2; end;
      Put2(@b, len, t[0] mod 100);  b[len + 2] := 48 + v div 100;  Put2(@b, len + 3, v mod 100);  len := len + 5;
    end;
    4: begin Put2(@b, 0, t[4]); Put2(@b, 2, t[5]); Put2(@b, 4, t[6]); Put2(@b, 6, t[7] div 10); len := 8; end;
    5: begin v := t[2]; if v = 0 then v := 7; b[0] := 48 + v; len := 1; end;
  end;
  s.Kind := kAlnum;  s.Flags := 0;
  if what = 6 then begin
    q := '';  for v := 1 to ParamCount do begin if v > 1 then q := q + ' '; q := q + ParamStr(v); end;
    CB_Move(@q[1], Length(q), @s, p, n, d);
  end
  else CB_Move(@b, len, @s, p, n, d);
end;

{ ------------------------------------------------- STRING, UNSTRING ---- }
var
  StD: PB;  StLen, StPos: LongInt;  StOver: Boolean;
  UnS: PB;  UnLen, UnPos, UnCnt, UnNDel, UnTally, UnHit: LongInt;
  UnDel: array[0..15] of PB;  UnDelL: array[0..15] of LongInt;  UnAll: array[0..15] of Boolean;
  SpaceDesc: TDesc;
procedure CB_StrBegin(d: PB; n, ptr: LongInt);
begin StD := d; StLen := n; StPos := ptr - 1; StOver := (ptr < 1) or (ptr > n); end;
function MatchAt(s: PB; i, n: LongInt; t: PB; tl: LongInt): Boolean;
var k: LongInt;
begin
  MatchAt := False;
  if (tl <= 0) or (i + tl > n) then Exit;
  for k := 0 to tl - 1 do if s^[i + k] <> t^[k] then Exit;
  MatchAt := True;
end;
procedure CB_StrAdd(s: PB; n: LongInt; del: PB; dl: LongInt);    { dl = 0: delimited by size }
var i: LongInt;
begin
  if StOver then Exit;
  if dl > 0 then
    for i := 0 to n - 1 do if MatchAt(s, i, n, del, dl) then begin n := i; Break; end;
  if StPos + n > StLen then begin n := StLen - StPos; StOver := True; end;
  _Move(s, At(StD, StPos), n);
  StPos := StPos + n;
end;
function CB_StrPtr: LongInt;
begin CB_StrPtr := StPos + 1; end;
function CB_StrOver: Boolean;
begin CB_StrOver := StOver; end;

procedure CB_UnBegin(s: PB; n, ptr: LongInt);
begin
  UnS := s;  UnLen := n;  UnPos := ptr - 1;  UnNDel := 0;  UnTally := 0;
  StOver := (ptr < 1) or (ptr > n);
  SpaceDesc.Kind := kAlnum;  SpaceDesc.Flags := 0;
end;
procedure CB_UnDelim(p: PB; n: LongInt; all: Boolean);
begin if UnNDel < 16 then begin UnDel[UnNDel] := p; UnDelL[UnNDel] := n; UnAll[UnNDel] := all; Inc(UnNDel); end; end;
function CB_UnInto(d: PB; n: LongInt; dd: PDesc): Boolean;      { False: nothing left }
var i, k, st: LongInt;
begin
  CB_UnInto := False;
  if StOver or (UnPos >= UnLen) then Exit;
  CB_UnInto := True;
  st := UnPos;  UnHit := -1;
  if UnNDel = 0 then begin
    k := n;
    if dd^.Kind = kDisp then if dd^.Flags and fSep <> 0 then Dec(k);
    if UnPos + k > UnLen then k := UnLen - UnPos;
    UnPos := UnPos + k;  UnCnt := k;
  end
  else begin
    i := UnPos;
    while (i < UnLen) and (UnHit < 0) do begin
      for k := 0 to UnNDel - 1 do if (UnHit < 0) and MatchAt(UnS, i, UnLen, UnDel[k], UnDelL[k]) then UnHit := k;
      if UnHit < 0 then Inc(i);
    end;
    UnCnt := i - st;
    if UnHit >= 0 then begin
      i := i + UnDelL[UnHit];
      if UnAll[UnHit] then while MatchAt(UnS, i, UnLen, UnDel[UnHit], UnDelL[UnHit]) do i := i + UnDelL[UnHit];
    end;
    UnPos := i;
  end;
  if UnCnt > 0 then CB_Move(At(UnS, st), UnCnt, @SpaceDesc, d, n, dd)
  else if IsNum(dd^.Kind) then CB_Move(At(UnS, 0), 0, @SpaceDesc, d, n, dd)
  else _Fill(d, n, 32);
  Inc(UnTally);
end;
procedure CB_UnDelIn(d: PB; n: LongInt; dd: PDesc);
begin if UnHit >= 0 then CB_Move(UnDel[UnHit], UnDelL[UnHit], @SpaceDesc, d, n, dd) else _Fill(d, n, 32); end;
function CB_UnCount: LongInt;
begin CB_UnCount := UnCnt; end;
function CB_UnTally: LongInt;
begin CB_UnTally := UnTally; end;
function CB_UnPtr: LongInt;
begin CB_UnPtr := UnPos + 1; end;
function CB_UnOver: Boolean;
begin CB_UnOver := StOver or (UnPos < UnLen); end;

{ ----------------------------------------------------------- INSPECT ---- }
var
  InP: PB;  InLen, InLo, InHi: LongInt;
  InMark, InOrg: PB;  InCap: LongInt;
procedure CB_InBegin(p: PB; n: LongInt);
begin
  InP := p;  InLen := n;
  if n > InCap then begin
    if InMark <> nil then FreeMem(InMark, InCap * 2);
    InCap := n + 256;  GetMem(InMark, InCap * 2);   { marks, then a copy of the text }
  end;
  _Fill(InMark, n, 0);  InOrg := @InMark^[InCap];  Move(p^, InOrg^, n);
end;
procedure CB_InRange;
begin InLo := 0; InHi := InLen; end;
procedure CB_InBefore(t: PB; n: LongInt);
var i: LongInt;
begin for i := 0 to InLen - 1 do if MatchAt(InOrg, i, InLen, t, n) then begin InHi := i; Exit; end; end;
procedure CB_InAfter(t: PB; n: LongInt);
var i: LongInt;
begin
  for i := 0 to InLen - 1 do if MatchAt(InOrg, i, InLen, t, n) then begin InLo := i + n; Exit; end;
  InLo := InLen;
end;
function Free(i, n: LongInt): Boolean;
var k: LongInt;
begin Free := False; for k := i to i + n - 1 do if InMark^[k] <> 0 then Exit; Free := True; end;
procedure Mark(i, n: LongInt; r: PB);
var k: LongInt;
begin for k := 0 to n - 1 do begin InMark^[i + k] := 1; if r <> nil then InP^[i + k] := r^[k]; end; end;
{ how: 0 characters, 1 all, 2 leading, 3 first, 4 trailing; r = nil when only counting }
function CB_InDo(how: LongInt; t: PB; n: LongInt; r: PB): LongInt;
var i, c: LongInt;
begin
  c := 0;
  if how = 0 then begin
    for i := InLo to InHi - 1 do if InMark^[i] = 0 then begin Mark(i, 1, r); Inc(c); end;
  end
  else if how = 4 then begin
    i := InHi - n;
    while i >= InLo do if MatchAt(InP, i, InHi, t, n) and Free(i, n) then begin Mark(i, n, r); Inc(c); i := i - n; end else Break;
  end
  else begin
    i := InLo;
    while i + n <= InHi do
      if MatchAt(InP, i, InHi, t, n) and Free(i, n) then begin
        Mark(i, n, r);  Inc(c);  i := i + n;
        if how = 3 then Break;
      end
      else if how = 2 then Break
      else Inc(i);
  end;
  CB_InDo := c;
end;
procedure CB_InConv(f: PB; n: LongInt; t: PB);
var i, k: LongInt;
begin
  for i := InLo to InHi - 1 do
    for k := 0 to n - 1 do if InP^[i] = f^[k] then begin InP^[i] := t^[k]; Break; end;
end;

{ ------------------------------------------------- intrinsic functions ---- }
function FnNew(n: LongInt): PB;
begin
  FnNext := (FnNext + 1) and 7;
  if FnCap[FnNext] < n then begin
    if FnBuf[FnNext] <> nil then FreeMem(FnBuf[FnNext], 0);
    FnCap[FnNext] := n + 64;  GetMem(FnBuf[FnNext], n + 64);
  end;
  FnLen := n;
  FnNew := FnBuf[FnNext];
end;
function CB_FnLen: LongInt;
begin CB_FnLen := FnLen; end;
function CB_FnCase(s: PB; n, mode: LongInt): PB;          { 0 upper, 1 lower, 2 reverse }
var r: PB; i, b: LongInt;
begin
  r := FnNew(n);
  for i := 0 to n - 1 do begin
    b := s^[i];
    if (mode = 0) and (b >= 97) and (b <= 122) then b := b - 32;
    if (mode = 1) and (b >= 65) and (b <= 90) then b := b + 32;
    if mode = 2 then r^[n - 1 - i] := b else r^[i] := b;
  end;
  CB_FnCase := r;
end;
function CB_FnTrim(s: PB; n, mode: LongInt): PB;          { 0 both, 1 leading, 2 trailing }
var r: PB; a, e: LongInt;
begin
  a := 0;  e := n;
  if mode <> 1 then while (e > 0) and (s^[e - 1] = 32) do Dec(e);
  if mode <> 2 then while (a < e) and (s^[a] = 32) do Inc(a);
  if e - a = 0 then begin a := 0; e := 1; r := FnNew(1); r^[0] := 32; FnLen := 1; end
  else begin r := FnNew(e - a); _Move(At(s, a), r, e - a); end;
  CB_FnTrim := r;
end;
function CB_FnChar(v: Int64): PB;
var r: PB;
begin r := FnNew(1); if (v < 1) or (v > 256) then r^[0] := 0 else r^[0] := v - 1; CB_FnChar := r; end;
function CB_FnDate: PB;
var r: PB; t: TTime;
begin
  GetLocalTime(@t);  r := FnNew(21);
  Put2(r, 0, t[0] div 100); Put2(r, 2, t[0] mod 100); Put2(r, 4, t[1]); Put2(r, 6, t[3]);
  Put2(r, 8, t[4]); Put2(r, 10, t[5]); Put2(r, 12, t[6]); Put2(r, 14, t[7] div 10);
  _Fill(At(r, 16), 5, 48);
  CB_FnDate := r;
end;
var CatP: PB;  CatN: LongInt;
procedure CB_CatBegin;
begin CatP := nil; CatN := 0; end;
procedure CB_CatAdd(s: PB; n: LongInt);
var r, o: PB; k: LongInt;
begin
  k := CatN;  o := CatP;  CatN := k + n;
  GetMem(r, CatN + 1);
  if k > 0 then _Move(o, r, k);
  _Move(s, At(r, k), n);
  if o <> nil then FreeMem(o, 0);
  CatP := r;
end;
function CB_CatEnd: PB;
var r: PB;
begin r := FnNew(CatN); _Move(CatP, r, CatN); if CatP <> nil then FreeMem(CatP, 0); CatP := nil; CB_CatEnd := r; end;
function CB_DText: PB;                                    { pops the stack as display text }
var g: TDig; r: PB; i, k, n: LongInt;
begin
  DigFromDec(g, DS[SP]);  Dec(SP);
  i := 0;  while (i < g.N - 1 - g.Scale) and (g.C[i] = 0) do Inc(i);
  while (g.Scale > 0) and (g.N > 1) and (g.C[g.N - 1] = 0) do begin Dec(g.N); Dec(g.Scale); end;
  r := FnNew(200);  n := 0;
  if g.Neg then begin r^[0] := 45; n := 1; end;
  k := g.N - 1 - g.Scale;
  if k < 0 then begin r^[n] := 48; Inc(n); end;
  while i <= k do begin r^[n] := g.C[i] + 48; Inc(n); Inc(i); end;
  if g.Scale > 0 then begin
    r^[n] := Ord(DecPt);  Inc(n);
    for i := 1 to g.Scale do begin r^[n] := DigAt(g, -i) + 48; Inc(n); end;
  end;
  FnLen := n;
  CB_DText := r;
end;
procedure DInteger(var a: TDec);                          { greatest integer not above a }
var t, o: TDec; i: LongInt; neg: Boolean;
begin
  if a.Scale <= 0 then Exit;
  neg := a.Neg;  t := a;
  i := DDown(a, a.Scale);
  if neg then begin
    o := a;  o.Neg := a.N > 0;  DAlign(o, t);
    if DCmpAbs(o, t) <> 0 then begin a.Neg := a.N > 0; DSet(o, -1, 0); DAdd(a, o); end;
  end;
end;
function IntOfDate(y, m, d: LongInt): LongInt;            { days since 1600-12-31 }
var n: LongInt;
begin n := y - 1601; IntOfDate := n * 365 + n div 4 - n div 100 + n div 400 + DayOfYear(y, m, d); end;
procedure DateOfInt(n: LongInt; var y, m, d: LongInt);
var k: LongInt;
begin
  y := 1601 + n div 366;
  while IntOfDate(y + 1, 1, 1) <= n do Inc(y);
  m := 12;
  while IntOfDate(y, m, 1) > n do Dec(m);
  d := n - IntOfDate(y, m, 1) + 1;
end;
{ numeric functions of one argument, on top of the stack }
procedure CB_Fn1(what: LongInt);
var x, r: Double; i, y, m, d: LongInt; v: Int64; t: TDec;
begin
  case what of
    1: DS[SP].Neg := False;                                                     { ABS }
    2: DInteger(DS[SP]);                                                        { INTEGER }
    3: if DS[SP].Scale > 0 then begin i := DDown(DS[SP], DS[SP].Scale); end;    { INTEGER-PART }
    4: if DS[SP].Scale > 0 then begin                                           { FRACTION-PART }
         t := DS[SP]; i := DDown(t, t.Scale); t.Neg := t.N > 0;
         if DS[SP].Neg then t.Neg := False;
         DAdd(DS[SP], t);
       end else DSet(DS[SP], 0, 0);
    20: begin                                                                   { FACTORIAL }
         v := CB_DToInt;  CB_DInt(1, 0);
         for i := 2 to v do DMulSmall(DS[SP], i);
       end;
    21: begin v := CB_DToInt; y := v div 10000; m := v div 100 mod 100; d := v mod 100; CB_DInt(IntOfDate(y, m, d), 0); end;
    22: begin v := CB_DToInt; DateOfInt(v, y, m, d); CB_DInt(Int64(y) * 10000 + m * 100 + d, 0); end;
    23: begin v := CB_DToInt; y := v div 1000; CB_DInt(IntOfDate(y, 1, 1) + v mod 1000 - 1, 0); end;
    24: begin v := CB_DToInt; DateOfInt(v, y, m, d); CB_DInt(Int64(y) * 1000 + DayOfYear(y, m, d), 0); end;
  else begin
      x := DToDouble(DS[SP]);  r := 0;
      case what of
        5: if x < 0 then DivZero := True else r := Sqrt(x);
        6: r := Sin(x);  7: r := Cos(x);  8: r := Sin(x) / Cos(x);
        9: r := ArcTan(x);
        10: if Abs(x) = 1 then r := x * Pi / 2 else r := ArcTan(x / Sqrt(1 - x * x));
        11: if x = 1 then r := 0 else if x = -1 then r := Pi else r := Pi / 2 - ArcTan(x / Sqrt(1 - x * x));
        12: if x <= 0 then DivZero := True else r := Ln(x);
        13: if x <= 0 then DivZero := True else r := _Log10(x);
        14: r := Exp(x);
        15: if x = Int(x) then r := Exp(x * Ln(10)) else r := Exp(x * Ln(10));
      end;
      DFromDouble(DS[SP], r);
    end;
  end;
  DNorm(DS[SP]);
end;
{ functions over n arguments: 0 max, 1 min, 2 sum, 3 mean, 4 mod, 5 rem, 6 ord-max, 7 ord-min, 8 range, 9 median }
procedure CB_FnN(what, n: LongInt);
var i, b, k: LongInt; t, u, q: TDec; bs, c: LongInt;
  function Less(x, y: LongInt): Boolean;
  begin
    Push;  DS[SP] := DS[x];  Push;  DS[SP] := DS[y];
    Less := CB_DCmp < 0;
  end;
begin
  bs := SP - n + 1;
  case what of
    0, 1, 6, 7: begin
      b := bs;
      for i := bs + 1 to SP do
        if (what = 0) or (what = 6) then begin if Less(b, i) then b := i; end
        else if Less(i, b) then b := i;
      if what >= 6 then DSet(t, b - bs + 1, 0) else t := DS[b];
    end;
    2, 3: begin
      DSet(t, 0, 0);
      for i := bs to SP do begin u := DS[i]; DAdd(t, u); end;
      if what = 3 then begin SP := bs; DS[bs] := t; CB_DInt(n, 0); CB_DDiv; Exit; end;
    end;
    4, 5: begin                                            { a - b * integer(a / b) }
      if DS[SP].N = 0 then begin DivZero := True; DSet(t, 0, 0); end
      else begin
        t := DS[bs];  u := DS[bs + 1];  k := 0;
        DAlign(t, u);  c := t.Scale;
        q := u;  DQuot(t, q, u);  t.Scale := c;  DNorm(t);  { t: remainder with the sign of a }
        if (what = 4) and (t.N > 0) and (t.Neg <> DS[bs + 1].Neg) then begin u := DS[bs + 1]; DAdd(t, u); end;
      end;
    end;
    8: begin
      b := bs;  k := bs;
      for i := bs + 1 to SP do begin if Less(b, i) then b := i; if Less(i, k) then k := i; end;
      t := DS[b];  u := DS[k];  if u.N > 0 then u.Neg := not u.Neg;  DAdd(t, u);
    end;
    9: begin
      for i := bs to SP - 1 do for k := i + 1 to SP do if Less(k, i) then begin t := DS[i]; DS[i] := DS[k]; DS[k] := t; end;
      t := DS[bs + n div 2];
      if not Odd(n) then begin u := DS[bs + n div 2 - 1]; DAdd(t, u); SP := bs; DS[bs] := t; CB_DInt(2, 0); CB_DDiv; Exit; end;
    end;
  end;
  SP := bs;  DS[SP] := t;
end;
procedure CB_FnRandom(seed: Int64; has: Boolean);
begin
  if has then RandSeed := seed;
  Push;  DFromDouble(DS[SP], Random);
end;
procedure CB_FnNumVal(s: PB; n: LongInt);
var g: TDig; i, k: LongInt; v: LongInt;
begin
  DigFromText(g, s, n);
  Push;  DSet(DS[SP], 0, 0);
  for i := 0 to g.N - 1 do begin
    DMulSmall(DS[SP], 10);
    if g.C[i] > 0 then with DS[SP] do if N = 0 then begin N := 1; D[0] := g.C[i]; end else D[0] := D[0] + g.C[i];
  end;
  DS[SP].Scale := g.Scale;  DS[SP].Neg := g.Neg and (DS[SP].N > 0);
end;

{ --------------------------------------------------- SCREEN SECTION ---- }
{ The compiler calls CB_ScBegin, then CB_ScPos and CB_ScItem for every item, then CB_ScShow or CB_ScAccept. When input
  or output is not a console (redirected), items are written one after another and a line is read for every field. }
function GetConsoleScreenBufferInfo(h: Int64; p: Pointer): LongInt; external 'kernel32.dll';
function SetConsoleCursorPosition(h: Int64; c: LongInt): LongInt; external 'kernel32.dll';
function SetConsoleTextAttribute(h: Int64; a: LongInt): LongInt; external 'kernel32.dll';
function FillConsoleOutputCharacterA(h: Int64; c: Char; n, at: LongInt; w: Pointer): LongInt; external 'kernel32.dll';
function FillConsoleOutputAttribute(h: Int64; a, n, at: LongInt; w: Pointer): LongInt; external 'kernel32.dll';
function WriteConsoleOutputCharacterA(h: Int64; p: Pointer; n, at: LongInt; w: Pointer): LongInt; external 'kernel32.dll';
function ReadConsoleInputA(h: Int64; p: Pointer; n: LongInt; r: Pointer): LongInt; external 'kernel32.dll';
function Beep(f, ms: LongInt): LongInt; external 'kernel32.dll';
const
  aHigh = 1;  aLow = 2;  aRev = 4;  aUnder = 8;  aBlink = 16;  aBlankScr = 32;  aBlankLine = 64;  aEOL = 128;  aEOS = 256;
  aBell = 512;  aSecure = 1024;  aAuto = 2048;  aReq = 4096;  aFull = 8192;  aInput = 16384;  aUpper = 32768;  aLower = 65536;
  MaxFld = 255;
type
  TFld = record
    Row, Col, Len, Flags, Att: LongInt;  Txt: PB;  Dsc: PDesc;  Num: Boolean;
  end;
var
  Fld: array[0..MaxFld] of TFld;  NFld: LongInt;
  ScIn, ScOut: Int64;  ScCon, ScInit, ScAcc, ScIns: Boolean;  ScDef: LongInt;
  ScRow, ScCol, ScEnd, ScLast, CrtStat: LongInt;          { position of the item being built; where the last one ended }
  ScInfo: array[0..10] of Integer;                        { CONSOLE_SCREEN_BUFFER_INFO: 0,1 size; 2,3 cursor; 4 colours; 5..8 window }
  ScOld: Pointer;

procedure ScGet;
var r: LongInt;
begin r := GetConsoleScreenBufferInfo(ScOut, @ScInfo); end;
function ScXY(row, col: LongInt): LongInt;
begin ScXY := ((ScInfo[6] + row - 1) shl 16) or ((ScInfo[5] + col - 1) and $FFFF); end;
function ScRows: LongInt;
begin ScRows := ScInfo[8] - ScInfo[6] + 1; end;
function ScCols: LongInt;
begin ScCols := ScInfo[7] - ScInfo[5] + 1; end;
procedure ScDone;                                         { leave the cursor below the form }
var r, k: LongInt;
begin
  ExitProc := ScOld;
  _Flush(Output);
  ScGet;
  k := ScLast;  if ScInfo[3] - ScInfo[6] + 1 > k then k := ScInfo[3] - ScInfo[6] + 1;
  if k > ScRows then k := ScRows;
  r := SetConsoleTextAttribute(ScOut, ScDef);
  r := SetConsoleCursorPosition(ScOut, ScXY(k, 1));
  _WLn(Output);  _Flush(Output);
end;
procedure ScStart;
var m: LongInt;
begin
  _Flush(Output);
  if not ScInit then begin
    ScInit := True;  ScIn := GetStdHandle(-10);  ScOut := GetStdHandle(-11);  m := 0;
    ScCon := (GetConsoleMode(ScOut, @m) <> 0) and (GetConsoleMode(ScIn, @m) <> 0);
    if ScCon then begin ScGet; ScDef := ScInfo[4] and $FF; ScOld := ExitProc; ExitProc := @ScDone; end else ScDef := 7;
    ScLast := 1;
  end;
  if ScCon then ScGet;
end;
procedure CB_ScBegin(accept: Boolean);
begin
  ScStart;  ScAcc := accept;  NFld := 0;
  ScRow := 1;  ScCol := 1;  ScEnd := 0;
end;
{ how: 0 not given, 1 absolute, 2 PLUS }
procedure CB_ScPos(lh, l, ch, c: LongInt);
begin
  if lh = 1 then ScRow := l else if lh = 2 then ScRow := ScRow + l;
  if ch = 1 then ScCol := c
  else if ch = 2 then ScCol := ScEnd + c
  else if lh <> 0 then ScCol := 1 else ScCol := ScEnd + 1;
  if ScRow < 1 then ScRow := 1;
  if ScCol < 1 then ScCol := 1;
  ScEnd := ScCol - 1;
end;
{ DISPLAY or ACCEPT without LINE and COLUMN: at the cursor }
procedure CB_ScHere;
begin
  if ScCon then begin ScRow := ScInfo[3] - ScInfo[6] + 1; ScCol := ScInfo[2] - ScInfo[5] + 1; end;
  ScEnd := ScCol - 1;
end;
procedure ScFill(row, col, n, att: LongInt);
var r, w: LongInt;
begin
  if n < 1 then Exit;
  r := FillConsoleOutputCharacterA(ScOut, ' ', n, ScXY(row, col), @w);
  r := FillConsoleOutputAttribute(ScOut, att, n, ScXY(row, col), @w);
end;
procedure ScText(row, col: LongInt; p: PB; n, att: LongInt);
var r, w: LongInt;
begin
  if (row > ScRows) or (col > ScCols) then Exit;
  if col + n - 1 > ScCols then n := ScCols - col + 1;
  if n < 1 then Exit;
  r := WriteConsoleOutputCharacterA(ScOut, p, n, ScXY(row, col), @w);
  r := FillConsoleOutputAttribute(ScOut, att, n, ScXY(row, col), @w);
  if row > ScLast then ScLast := row;
end;
procedure ScCursor(row, col: LongInt);
var r: LongInt;
begin
  if row > ScRows then row := ScRows;
  if col > ScCols then col := ScCols;
  r := SetConsoleCursorPosition(ScOut, ScXY(row, col));
end;
procedure ScField(var f: TFld);                           { an input field with its prompt characters }
var b: array[0..255] of Byte; i: LongInt;
begin
  for i := 0 to f.Len - 1 do
    if f.Txt^[i] = 32 then b[i] := 95 else if f.Flags and aSecure <> 0 then b[i] := 42 else b[i] := f.Txt^[i];
  ScText(f.Row, f.Col, @b, f.Len, f.Att);
end;
function ScAttr(fl, fg, bg: LongInt): LongInt;
var a: LongInt;
begin
  if fg < 0 then fg := ScDef and 15;
  if bg < 0 then bg := (ScDef shr 4) and 15;
  if fl and aHigh <> 0 then fg := fg or 8;
  if fl and aLow <> 0 then fg := fg and 7;
  if fl and aBlink <> 0 then bg := bg or 8;
  a := (fg and 15) or ((bg and 15) shl 4);
  if fl and aRev <> 0 then a := (bg and 15) or ((fg and 15) shl 4);
  if fl and aUnder <> 0 then a := a or $8000;
  ScAttr := a;
end;
var ScNumBuf: array[0..255] of Byte;
procedure CB_ScItem(fl, fg, bg: LongInt; p: PB; n: LongInt; d: PDesc);
var a, i, r: LongInt;
begin
  a := ScAttr(fl, fg, bg);
  if ScCon and not ScAcc then begin
    if fl and aBlankScr <> 0 then begin for i := 1 to ScRows do ScFill(i, 1, ScCols, a); ScLast := 1; end;
    if fl and aBlankLine <> 0 then ScFill(ScRow, 1, ScCols, a);
  end;
  if (fl and aBell <> 0) and not ScAcc then r := Beep(800, 80);
  if (p <> nil) and (d <> nil) and (fl and aInput = 0) then if IsNum(d^.Kind) then begin
    Capt := @ScNumBuf;  CaptN := 0;  DispNum(p, n, d);  Capt := nil;  p := @ScNumBuf;  n := CaptN;
  end;
  if n > 255 then if fl and aInput <> 0 then n := 255;
  if p <> nil then begin
    if fl and aInput <> 0 then begin
      if NFld <= MaxFld then with Fld[NFld] do begin Row := ScRow; Col := ScCol; Len := n; Flags := fl; Att := a; Txt := p; Dsc := d; Num := IsNum(d^.Kind) or (d^.Kind = kNumEd); end;
      if ScCon then ScField(Fld[NFld]) else if not ScAcc then begin _PutBuf(Output, p, n); _WLn(Output); end;
      if NFld < MaxFld then Inc(NFld);
    end
    else if not ScAcc then
      if ScCon then ScText(ScRow, ScCol, p, n, a) else begin _PutBuf(Output, p, n); _WLn(Output); end;
    ScEnd := ScCol + n - 1;
  end;
  if ScCon and not ScAcc then begin
    if fl and aEOL <> 0 then ScFill(ScRow, ScEnd + 1, ScCols - ScEnd, a);
    if fl and aEOS <> 0 then begin ScFill(ScRow, ScEnd + 1, ScCols - ScEnd, a); for i := ScRow + 1 to ScRows do ScFill(i, 1, ScCols, a); end;
  end;
end;
procedure CB_ScShow;
begin if ScCon then ScCursor(ScRow, ScEnd + 1); end;

{ the typed text becomes the value of the field: numbers are aligned }
procedure ScStore(var f: TFld);
var t: array[0..255] of Byte; i, n, k: LongInt; s, d: TDesc; pt: Boolean;
begin
  if not f.Num then Exit;
  n := 0;  pt := False;
  for i := 0 to f.Len - 1 do if f.Txt^[i] <> 32 then begin t[n] := f.Txt^[i]; if t[n] = Ord(DecPt) then pt := True; Inc(n); end;
  if n = 0 then begin t[0] := 48; n := 1; end;
  s.Kind := kAlnum;  s.Flags := 0;  d := f.Dsc^;
  if (d.Kind = kDisp) and not pt then d.Scale := 0;      { PIC 9(3)V99 typed without a point: the digits as they are }
  CB_Move(@t, n, @s, f.Txt, f.Len, @d);
end;
function ScKey(var ch: LongInt): LongInt;                 { virtual key code; ch: the character, 0 if none }
var e: array[0..9] of Integer; r, n: LongInt;             { INPUT_RECORD: 0 type; 2 down; 4 repeat; 5 key; 6 scan; 7 char; 8 state }
begin
  repeat
    n := 0;  r := ReadConsoleInputA(ScIn, @e, 1, @n);
    if (r = 0) or (n = 0) then begin ch := 0; ScKey := 27; Exit; end;
  until (e[0] = 1) and (e[2] <> 0) and (e[5] <> 16) and (e[5] <> 17) and (e[5] <> 18);
  ch := e[7] and 255;  n := e[5];
  if (n = 9) and (e[8] and 16 <> 0) then n := 1009;       { Shift+Tab }
  if (n >= 112) and (n <= 123) and (e[8] and 16 <> 0) then n := n + 12;
  ScKey := n;
end;
function Filled(var f: TFld): LongInt;
var i: LongInt;
begin i := f.Len; while (i > 0) and (f.Txt^[i - 1] = 32) do Dec(i); Filled := i; end;
function FieldOK(var f: TFld): Boolean;                   { REQUIRED and FULL }
var n: LongInt;
begin
  n := Filled(f);  FieldOK := True;
  if (f.Flags and aReq <> 0) and (n = 0) then FieldOK := False;
  if (f.Flags and aFull <> 0) and (n > 0) and (n < f.Len) then FieldOK := False;
end;
{ edits the fields; True when Enter (or AUTO in the last field) ended it, False for a function key or Esc }
function CB_ScAccept: Boolean;
var i, at, k, ch, j, r: LongInt; fresh, done: Boolean;
  procedure Go(n: LongInt);
  begin
    if not FieldOK(Fld[i]) then begin r := Beep(800, 80); Exit; end;
    ScStore(Fld[i]);  ScField(Fld[i]);
    i := n;  at := 0;  fresh := True;
    if i < 0 then i := NFld - 1;
    if i >= NFld then i := 0;
  end;
  procedure Finish(code: LongInt);
  var q: LongInt;
  begin
    if code = 0 then
      for q := 0 to NFld - 1 do if not FieldOK(Fld[q]) then begin i := q; at := 0; fresh := True; r := Beep(800, 80); Exit; end;
    CrtStat := code;  done := True;
  end;
begin
  CB_ScAccept := True;  CrtStat := 0;
  if NFld = 0 then begin
    if ScCon then repeat k := ScKey(ch) until (k = 13) or (k = 27) else ReadLine;
    Exit;
  end;
  if not ScCon then begin
    _Flush(Output);
    for i := 0 to NFld - 1 do begin
      ReadLine;
      for j := 0 to Fld[i].Len - 1 do if j < LineLen then Fld[i].Txt^[j] := LineBuf[j] else if (LineLen > 0) or not Fld[i].Num then Fld[i].Txt^[j] := 32;
      ScStore(Fld[i]);
    end;
    Exit;
  end;
  i := 0;  at := 0;  done := False;  fresh := True;
  repeat
    with Fld[i] do begin
      ScCursor(Row, Col + at);
      k := ScKey(ch);
      if (ch >= 32) and (ch <> 127) then begin
        if Flags and aUpper <> 0 then if (ch >= 97) and (ch <= 122) then ch := ch - 32;
        if Flags and aLower <> 0 then if (ch >= 65) and (ch <= 90) then ch := ch + 32;
        if Num and not (((ch >= 48) and (ch <= 57)) or (ch = 43) or (ch = 45) or (ch = 32) or (ch = 44) or (ch = 46) or (ch = Ord(CurSym))) then
          r := Beep(800, 80)
        else begin
          if Num and fresh then begin _Fill(Txt, Len, 32); at := 0; end;      { typing over a number starts a new one }
          fresh := False;
          if at >= Len then at := Len - 1;
          if ScIns then for j := Len - 1 downto at + 1 do Txt^[j] := Txt^[j - 1];
          Txt^[at] := ch;  Inc(at);
          ScField(Fld[i]);
          if at >= Len then
            if Flags and aAuto <> 0 then begin if i = NFld - 1 then begin if FieldOK(Fld[i]) then Finish(0); end else Go(i + 1); end
            else at := Len - 1;
        end;
      end
      else case k of
        13: Finish(0);
        27: Finish(2005);
        33: Finish(2001);
        34: Finish(2002);
        9, 40: Go(i + 1);
        1009, 38: Go(i - 1);
        37: begin fresh := False; if at > 0 then Dec(at); end;
        39: begin fresh := False; if at < Len - 1 then Inc(at); end;
        36: begin fresh := False; at := 0; end;
        35: begin fresh := False; at := Filled(Fld[i]); if at >= Len then at := Len - 1; end;
        45: ScIns := not ScIns;
        46: begin fresh := False; for j := at to Len - 2 do Txt^[j] := Txt^[j + 1]; Txt^[Len - 1] := 32; ScField(Fld[i]); end;
        8: begin
          fresh := False;
          if (at = Len - 1) and (Txt^[at] <> 32) then Txt^[at] := 32
          else if at > 0 then begin Dec(at); for j := at to Len - 2 do Txt^[j] := Txt^[j + 1]; Txt^[Len - 1] := 32; end;
          ScField(Fld[i]);
        end;
      else if (k >= 112) and (k <= 135) then Finish(1001 + k - 112);
      end;
    end;
  until done;
  for i := 0 to NFld - 1 do begin ScStore(Fld[i]); ScField(Fld[i]); end;
  ScGet;  ScCursor(Fld[NFld - 1].Row, Fld[NFld - 1].Col + Fld[NFld - 1].Len);
  CB_ScAccept := CrtStat = 0;
end;

{ -------------------------------------------------------------- files ---- }
const
  orgSeq = 0;  orgLine = 1;  orgRel = 2;  orgIdx = 3;
  mClosed = 0;  mInput = 1;  mOutput = 2;  mIO = 3;  mExtend = 4;
type
  TKey = record Off, Len: LongInt; Dup: LongInt; end;
  PLongs = ^TLongs;  TLongs = array[0..400000000] of LongInt;
  PPtrs = ^TPtrs;  TPtrs = array[0..200000000] of PB;
  
  PIx = ^TIx;
  TIx = record
    H: Int64;  PSize, Pages, Slots, FreeS, Count: LongInt;  Seq: Int64;
    Root: array[0..7] of LongInt;  Dirty: Boolean;  Changes: LongInt;
    HPage, HIdx, HStamp: LongInt;                         { where the last record was found, if nothing changed since }
    FPage: array[0..255] of LongInt;  FDirty: array[0..255] of Boolean;  FBuf: array[0..255] of PB;
    Cur, Tgt, Prom, Work, Old: PB;
  end;
  PFile = ^TFile;
  TFile = record
    { filled in by the compiler }
    Org, RecLen, MinLen, Access, Optional, NKeys: LongInt;
    Rec: PB;  Status: PB;  Name: PB;  NameLen: LongInt;
    RelKey: PB;  RelDesc: PDesc;  VarLen: PB;  VarDesc: PDesc;
    Keys: array[0..7] of TKey;
    { working area }
    Handle: Int64;  Mode: LongInt;  Code: LongInt;  Eof: Boolean;  LastRead: LongInt;
    BPos, BLen: LongInt;  Buf: PB;  FPos: Int64;
    Recs: PPtrs;  Live: PB;  Slots, Cap: LongInt;
    Ix: PIx;  Next: PFile;                                { the next open file }
    CurKey, CurPos: LongInt;  Listed: Boolean;
    Spot: Byte;     { 0: CurPos is just after the record read last; 1: on the record START found; 2: between two records }
  end;
const BufSize = 32768;
var TmpName: array[0..519] of Byte;

procedure SetStat(f: PFile; c: LongInt);
begin
  f^.Code := c;
  if f^.Status <> nil then begin f^.Status^[0] := 48 + c div 10; f^.Status^[1] := 48 + c mod 10; end;
end;
function CB_FCode(f: PFile): LongInt;
begin CB_FCode := f^.Code; end;
{ stop the program when nobody looks at the error }
procedure CB_FCheck(f: PFile; line: LongInt);
var s, t: string;
begin
  if (f^.Code < 10) or (f^.Status <> nil) then Exit;
  Str(f^.Code, s);
  case f^.Code of
    10: t := 'end of file';  35: t := 'file not found';  37: t := 'access denied';
    41: t := 'the file is already open';  42: t := 'the file is not open';
    22: t := 'duplicate key';  23: t := 'record not found';  21: t := 'keys are out of order';
    43: t := 'REWRITE or DELETE without a successful READ';  46: t := 'READ after the end of the file';
    47: t := 'the file is not open for input';  48: t := 'the file is not open for output';
    39: t := 'the file does not have the record size or keys this program describes';
    49: t := 'the file is not open for I-O';  30: t := 'disk error';
  else t := 'file error';
  end;
  Fatal('file status ' + s + ', ' + t, line);
end;
procedure FFlush(f: PFile);
var n: LongInt;
begin
  if f^.BPos > 0 then if WriteFile(f^.Handle, f^.Buf, f^.BPos, @n, nil) = 0 then SetStat(f, 30);
  f^.BPos := 0;
end;
procedure FPut(f: PFile; p: PB; n: LongInt);
var k: LongInt;
begin
  while n > 0 do begin
    if f^.BPos = BufSize then FFlush(f);
    k := BufSize - f^.BPos;  if k > n then k := n;
    _Move(p, At(f^.Buf, f^.BPos), k);
    f^.BPos := f^.BPos + k;  p := At(p, k);  n := n - k;
  end;
end;
function FGetC(f: PFile): LongInt;
var n: LongInt;
begin
  if f^.BPos >= f^.BLen then begin
    n := 0;  f^.FPos := f^.FPos + f^.BLen;
    if ReadFile(f^.Handle, f^.Buf, BufSize, @n, nil) = 0 then n := 0;
    f^.BPos := 0;  f^.BLen := n;
    if n = 0 then begin FGetC := -1; Exit; end;
  end;
  FGetC := f^.Buf^[f^.BPos];  Inc(f^.BPos);
end;
procedure FSeek(f: PFile; at: Int64);
var r: LongInt;
begin r := SetFilePointerEx(f^.Handle, at, nil, 0); end;

procedure Grow(f: PFile; need: LongInt);
var n: LongInt; r: PPtrs; l: PB;
begin
  if need <= f^.Cap then Exit;
  n := f^.Cap * 2;  if n < 64 then n := 64;  if n < need then n := need + 64;
  GetMem(r, Int64(n) * 8);  GetMem(l, n);
  _Fill(r, Int64(n) * 8, 0);  _Fill(l, n, 0);
  if f^.Cap > 0 then begin
    _Move(f^.Recs, r, Int64(f^.Cap) * 8);  _Move(f^.Live, l, f^.Cap);
    FreeMem(f^.Recs, 0);  FreeMem(f^.Live, 0);
  end;
  f^.Recs := r;  f^.Live := l;
  f^.Cap := n;
end;
procedure PutSlot(f: PFile; slot: LongInt);                { one byte of status, then the record }
var n: LongInt; b: Byte;
begin
  FSeek(f, Int64(slot) * (f^.RecLen + 1));
  b := 32;  if f^.Live^[slot] <> 0 then b := 42;
  if WriteFile(f^.Handle, @b, 1, @n, nil) = 0 then SetStat(f, 30);
  if f^.Recs^[slot] <> nil then if WriteFile(f^.Handle, f^.Recs^[slot], f^.RecLen, @n, nil) = 0 then SetStat(f, 30);
end;
procedure LoadKeyed(f: PFile);
var c, i, n: LongInt; r: PB; live: Boolean;
begin
  n := 0;
  repeat
    c := FGetC(f);
    if c < 0 then Break;
    live := c = 42;
    GetMem(r, f^.RecLen);
    for i := 0 to f^.RecLen - 1 do begin c := FGetC(f); if c < 0 then c := 32; r^[i] := c; end;
    Grow(f, n + 1);
    f^.Recs^[n] := r;  f^.Live^[n] := Ord(live);  f^.Slots := n + 1;
    Inc(n);
  until False;
end;
procedure FreeKeyed(f: PFile);
var i: LongInt;
begin
  for i := 0 to f^.Slots - 1 do if f^.Recs^[i] <> nil then FreeMem(f^.Recs^[i], 0);
  if f^.Cap > 0 then begin
    FreeMem(f^.Recs, 0);  FreeMem(f^.Live, 0);
  end;
  f^.Cap := 0;  f^.Slots := 0;
end;

{ ---- indexed files: NAME.DAT holds the records, NAME.IDX a B+tree for every key -------------------------------------
  .DAT: fixed-size records, each followed by a line feed (live) or a zero byte (deleted).
  .IDX: page 0 is the header; a tree page has 16 bytes of header, then entries: key, 8-byte sequence number that keeps
  duplicates in the order they were written, and the record number (leaf) or page number (inner page).
  The index is marked while it is being changed. If a program is killed before CLOSE, or the .IDX is missing, the next
  OPEN builds it again from the .DAT. }
var PathD, PathI, PathO: array[0..527] of Byte;

function GetL(p: PB; o: LongInt): LongInt;
begin GetL := PLong(At(p, o))^; end;
procedure PutL(p: PB; o, v: LongInt);
begin PLong(At(p, o))^ := v; end;
function XRead(h, at: Int64; p: PB; n: LongInt): LongInt;
var r, k: LongInt;
begin r := SetFilePointerEx(h, at, nil, 0); k := 0; if ReadFile(h, p, n, @k, nil) = 0 then k := 0; XRead := k; end;
function XWrite(h, at: Int64; p: PB; n: LongInt): Boolean;
var r, k: LongInt;
begin r := SetFilePointerEx(h, at, nil, 0); k := 0; r := WriteFile(h, p, n, @k, nil); XWrite := (r <> 0) and (k = n); end;
function XSize(h: Int64): Int64;
var r: LongInt; n: Int64;
begin n := 0; r := SetFilePointerEx(h, 0, @n, 2); XSize := n; end;

procedure IxFlushFrame(f: PFile; i: LongInt);
var x: PIx;
begin
  x := f^.Ix;
  if x^.FDirty[i] then if not XWrite(x^.H, Int64(x^.FPage[i]) * x^.PSize, x^.FBuf[i], x^.PSize) then SetStat(f, 30);
  x^.FDirty[i] := False;
end;
{ the page stays valid until another page is asked for }
function IxPage(f: PFile; n: LongInt; change: Boolean): PB;
var x: PIx; i, k: LongInt;
begin
  x := f^.Ix;  i := n and 255;
  if x^.FBuf[i] = nil then begin GetMem(x^.FBuf[i], x^.PSize); x^.FPage[i] := 0; end;
  if x^.FPage[i] <> n then begin
    if x^.FPage[i] <> 0 then IxFlushFrame(f, i);
    k := XRead(x^.H, Int64(n) * x^.PSize, x^.FBuf[i], x^.PSize);
    if k < x^.PSize then _Fill(At(x^.FBuf[i], k), x^.PSize - k, 0);
    x^.FPage[i] := n;
  end;
  if change then x^.FDirty[i] := True;
  IxPage := x^.FBuf[i];
end;
procedure IxHeader(f: PFile; dirty: Boolean);
var x: PIx; k: LongInt; w: PB;
begin
  x := f^.Ix;  w := x^.Work;
  _Fill(w, x^.PSize, 0);
  w^[0] := 67; w^[1] := 79; w^[2] := 66; w^[3] := 54; w^[4] := 52; w^[5] := 73; w^[6] := 88; w^[7] := 49;      { COB64IX1 }
  PutL(w, 8, x^.PSize);  PutL(w, 12, f^.RecLen);  PutL(w, 16, f^.NKeys);  PutL(w, 20, Ord(dirty));
  PutL(w, 24, x^.Pages);  PutL(w, 28, x^.Slots);  PutL(w, 32, x^.FreeS);  PutL(w, 36, x^.Count);
  PI64(At(w, 40))^ := x^.Seq;
  for k := 0 to f^.NKeys - 1 do begin
    PutL(w, 48 + k * 16, f^.Keys[k].Off);  PutL(w, 52 + k * 16, f^.Keys[k].Len);
    PutL(w, 56 + k * 16, f^.Keys[k].Dup);  PutL(w, 60 + k * 16, x^.Root[k]);
  end;
  if not XWrite(x^.H, 0, w, x^.PSize) then SetStat(f, 30);
  x^.Dirty := dirty;
end;
procedure IxTouch(f: PFile);
begin if not f^.Ix^.Dirty then IxHeader(f, True); Inc(f^.Ix^.Changes); end;
function IxNew(f: PFile): LongInt;
var x: PIx; p: PB;
begin x := f^.Ix; IxNew := x^.Pages; p := IxPage(f, x^.Pages, True); _Fill(p, x^.PSize, 0); Inc(x^.Pages); end;
function IxCmp(a, b: PB; n: LongInt): LongInt;
var i, d: LongInt;
begin
  IxCmp := 0;
  for i := 0 to n - 1 do begin d := a^[i] - b^[i]; if d <> 0 then begin IxCmp := d; Exit; end; end;
end;
{ the number of entries below t (or not above it) }
function IxPos(p, t: PB; kl: LongInt; after: Boolean): LongInt;
var lo, hi, m, c: LongInt;
begin
  lo := 0;  hi := GetL(p, 4);
  while lo < hi do begin
    m := (lo + hi) shr 1;
    c := IxCmp(At(p, 16 + m * (kl + 12)), t, kl + 8);
    if (c < 0) or (after and (c = 0)) then lo := m + 1 else hi := m;
  end;
  IxPos := lo;
end;
{ key k of record r with a sequence number, in t }
procedure IxMake(f: PFile; k: LongInt; r, t: PB; seq: Int64);
var i, l: LongInt;
begin
  l := f^.Keys[k].Len;
  _Move(At(r, f^.Keys[k].Off), t, l);
  for i := 7 downto 0 do begin t^[l + i] := seq and 255; seq := seq shr 8; end;
end;
{ the first entry >= t (or > t): page and index; page 0 if there is none }
procedure IxFind(f: PFile; k: LongInt; t: PB; after: Boolean; var pg, ix: LongInt);
var p: PB; i, kl: LongInt;
begin
  kl := f^.Keys[k].Len;  pg := f^.Ix^.Root[k];
  p := IxPage(f, pg, False);
  while p^[0] = 0 do begin
    i := IxPos(p, t, kl, True) - 1;  if i < 0 then i := 0;
    pg := GetL(p, 16 + i * (kl + 12) + kl + 8);
    p := IxPage(f, pg, False);
  end;
  ix := IxPos(p, t, kl, after);
  while ix >= GetL(p, 4) do begin
    pg := GetL(p, 8);  ix := 0;
    if pg = 0 then Exit;
    p := IxPage(f, pg, False);
  end;
end;
{ the last entry < t (or <= t) }
procedure IxFindBack(f: PFile; k: LongInt; t: PB; same: Boolean; var pg, ix: LongInt);
var p: PB; i, kl: LongInt;
begin
  kl := f^.Keys[k].Len;  pg := f^.Ix^.Root[k];
  p := IxPage(f, pg, False);
  while p^[0] = 0 do begin
    if t = nil then i := GetL(p, 4) - 1 else i := IxPos(p, t, kl, True) - 1;
    if i < 0 then i := 0;
    pg := GetL(p, 16 + i * (kl + 12) + kl + 8);
    p := IxPage(f, pg, False);
  end;
  if t = nil then ix := GetL(p, 4) - 1 else ix := IxPos(p, t, kl, same) - 1;
  while ix < 0 do begin
    pg := GetL(p, 12);
    if pg = 0 then Exit;
    p := IxPage(f, pg, False);  ix := GetL(p, 4) - 1;
  end;
end;
function IxEntry(f: PFile; k, pg, ix: LongInt): PB;
begin IxEntry := At(IxPage(f, pg, False), 16 + ix * (f^.Keys[k].Len + 12)); end;
function IxSlot(f: PFile; k, pg, ix: LongInt): LongInt;
begin IxSlot := GetL(IxEntry(f, k, pg, ix), f^.Keys[k].Len + 8); end;

{ put entry e into page pg; split the page if it is full. The new right-hand page is announced in Prom. }
procedure IxPut(f: PFile; pg, q, es: LongInt; e: PB; var split: Boolean);
var x: PIx; p: PB; n, max, l, np, nx: LongInt; leaf: Byte;
begin
  x := f^.Ix;  split := False;
  p := IxPage(f, pg, True);  n := GetL(p, 4);  max := (x^.PSize - 16) div es;
  if n < max then begin
    _Move(At(p, 16 + q * es), At(p, 16 + (q + 1) * es), (n - q) * es);
    _Move(e, At(p, 16 + q * es), es);
    PutL(p, 4, n + 1);  Exit;
  end;
  _Move(At(p, 16), x^.Work, q * es);
  _Move(e, At(x^.Work, q * es), es);
  _Move(At(p, 16 + q * es), At(x^.Work, (q + 1) * es), (n - q) * es);
  Inc(n);  leaf := p^[0];  nx := GetL(p, 8);
  l := n div 2;  if (q = n - 1) and (nx = 0) then l := n - 1;      { records written in key order fill the pages }
  _Move(x^.Work, At(p, 16), l * es);  PutL(p, 4, l);  PutL(p, 8, x^.Pages);
  np := IxNew(f);  p := IxPage(f, np, True);
  p^[0] := leaf;  PutL(p, 4, n - l);  PutL(p, 8, nx);  PutL(p, 12, pg);
  _Move(At(x^.Work, l * es), At(p, 16), (n - l) * es);
  if nx <> 0 then begin p := IxPage(f, nx, True); PutL(p, 12, np); end;
  _Move(At(x^.Work, l * es), x^.Prom, es - 4);  PutL(x^.Prom, es - 4, np);
  split := True;
end;
procedure IxIns(f: PFile; k, pg: LongInt; e: PB; var split: Boolean);
var p: PB; i, kl: LongInt;
begin
  kl := f^.Keys[k].Len;
  p := IxPage(f, pg, False);
  if p^[0] <> 0 then begin IxPut(f, pg, IxPos(p, e, kl, True), kl + 12, e, split); Exit; end;
  i := IxPos(p, e, kl, True) - 1;  if i < 0 then i := 0;
  IxIns(f, k, GetL(p, 16 + i * (kl + 12) + kl + 8), e, split);
  if split then IxPut(f, pg, i + 1, kl + 12, f^.Ix^.Prom, split);
end;
procedure IxAdd(f: PFile; k: LongInt; r: PB; slot: LongInt);
var x: PIx; kl, np: LongInt; split: Boolean; p: PB; s: Int64;
begin
  x := f^.Ix;  kl := f^.Keys[k].Len;  s := 0;
  if f^.Keys[k].Dup <> 0 then begin Inc(x^.Seq); s := x^.Seq; end;
  IxMake(f, k, r, x^.Tgt, s);  PutL(x^.Tgt, kl + 8, slot);
  IxIns(f, k, x^.Root[k], x^.Tgt, split);
  if split then begin                                     { a new root over the two halves }
    np := IxNew(f);  p := IxPage(f, np, True);
    PutL(p, 4, 2);  PutL(p, 16 + kl + 8, x^.Root[k]);
    _Move(x^.Prom, At(p, 16 + kl + 12), kl + 12);
    x^.Root[k] := np;
  end;
end;
procedure IxDel(f: PFile; k: LongInt; r: PB; slot: LongInt);
var x: PIx; kl, pg, ix, n: LongInt; p: PB;
begin
  x := f^.Ix;  kl := f^.Keys[k].Len;
  IxMake(f, k, r, x^.Tgt, 0);
  IxFind(f, k, x^.Tgt, False, pg, ix);
  while pg <> 0 do begin
    p := IxPage(f, pg, False);
    while ix < GetL(p, 4) do begin
      if GetL(p, 16 + ix * (kl + 12) + kl + 8) = slot then begin
        p := IxPage(f, pg, True);  n := GetL(p, 4);
        _Move(At(p, 16 + (ix + 1) * (kl + 12)), At(p, 16 + ix * (kl + 12)), (n - ix - 1) * (kl + 12));
        PutL(p, 4, n - 1);  Exit;
      end;
      Inc(ix);
    end;
    pg := GetL(p, 8);  ix := 0;
  end;
end;
{ is the key of r there? }
function IxHas(f: PFile; k: LongInt; r: PB; var pg, ix: LongInt): Boolean;
var x: PIx;
begin
  x := f^.Ix;  IxMake(f, k, r, x^.Tgt, 0);
  IxFind(f, k, x^.Tgt, False, pg, ix);
  IxHas := False;
  if pg <> 0 then IxHas := IxCmp(IxEntry(f, k, pg, ix), x^.Tgt, f^.Keys[k].Len) = 0;
end;
function DatRead(f: PFile; slot: LongInt; p: PB): Boolean;
begin DatRead := XRead(f^.Handle, Int64(slot) * (f^.RecLen + 1), p, f^.RecLen) = f^.RecLen; end;
procedure DatWrite(f: PFile; slot: LongInt; p: PB; mark: Byte);     { Old is used to write record and mark in one go }
begin
  if p <> f^.Ix^.Old then _Move(p, f^.Ix^.Old, f^.RecLen);
  f^.Ix^.Old^[f^.RecLen] := mark;
  if not XWrite(f^.Handle, Int64(slot) * (f^.RecLen + 1), f^.Ix^.Old, f^.RecLen + 1) then SetStat(f, 30);
end;
procedure IxStart(f: PFile; h: Int64);                    { memory for an open index }
var x: PIx; i, e: LongInt;
begin
  GetMem(x, SizeOf(TIx));  _Fill(x, SizeOf(TIx), 0);
  f^.Ix := x;  x^.H := h;  e := 0;
  for i := 0 to f^.NKeys - 1 do if f^.Keys[i].Len + 12 > e then e := f^.Keys[i].Len + 12;
  x^.PSize := 4096;  while (x^.PSize - 16) div e < 8 do x^.PSize := x^.PSize * 2;
  GetMem(x^.Cur, e);  GetMem(x^.Tgt, e);  GetMem(x^.Prom, e);  GetMem(x^.Work, x^.PSize + e);  GetMem(x^.Old, f^.RecLen + 1);
end;
procedure IxEmpty(f: PFile);
var x: PIx; k, n: LongInt; p: PB;
begin
  x := f^.Ix;  k := SetFilePointerEx(x^.H, 0, nil, 0);  k := SetEndOfFile(x^.H);
  x^.Pages := 1;  x^.Slots := 0;  x^.FreeS := 0;  x^.Count := 0;  x^.Seq := 0;
  for k := 0 to f^.NKeys - 1 do begin n := IxNew(f); x^.Root[k] := n; p := IxPage(f, n, True); p^[0] := 1; end;
  IxHeader(f, True);
end;
procedure IxStop(f: PFile; save: Boolean);
var x: PIx; i: LongInt;
begin
  x := f^.Ix;
  if x = nil then Exit;
  if save and x^.Dirty then begin
    for i := 0 to 255 do if x^.FBuf[i] <> nil then if x^.FPage[i] <> 0 then IxFlushFrame(f, i);
    IxHeader(f, False);
  end;
  i := CloseHandle(x^.H);
  for i := 0 to 255 do if x^.FBuf[i] <> nil then FreeMem(x^.FBuf[i], 0);
  FreeMem(x^.Cur, 0);  FreeMem(x^.Tgt, 0);  FreeMem(x^.Prom, 0);  FreeMem(x^.Work, 0);  FreeMem(x^.Old, 0);
  FreeMem(x, 0);  f^.Ix := nil;
end;
procedure IxRebuild(f: PFile);
var x: PIx; s, k: LongInt; p: PB;
begin
  IxEmpty(f);  x := f^.Ix;  s := 0;  GetMem(p, f^.RecLen + 1);
  while XRead(f^.Handle, Int64(s) * (f^.RecLen + 1), p, f^.RecLen + 1) >= f^.RecLen do begin
    if p^[f^.RecLen] <> 0 then begin for k := 0 to f^.NKeys - 1 do IxAdd(f, k, p, s); Inc(x^.Count); end
    else if f^.RecLen >= 4 then begin                     { chain the deleted ones for use again }
      PutL(p, 0, x^.FreeS);  x^.FreeS := s + 1;  DatWrite(f, s, p, 0);
    end;
    Inc(s);
  end;
  x^.Slots := s;  FreeMem(p, 0);
end;
function XOpen(path: PB; write: Boolean; disp: LongInt): Int64;
var acc: Int64;
begin acc := $080000000; if write then acc := $0C0000000; XOpen := CreateFileA(path, acc, 1, nil, disp, 128, 0); end;
{ files of COB64 1.0 and 1.1: one file, the mark before the record. Converted once; the original is kept as NAME.OLD }
function OldLayout(f: PFile; path: PB): Boolean;
var h: Int64; r: LongInt; p: PB;
begin
  OldLayout := False;  h := XOpen(path, False, 3);
  if h = -1 then Exit;
  GetMem(p, f^.RecLen + 1);
  if (XSize(h) mod (f^.RecLen + 1) = 0) and (XRead(h, 0, p, f^.RecLen + 1) = f^.RecLen + 1) then
    OldLayout := ((p^[0] = 42) or (p^[0] = 32)) and (p^[f^.RecLen] <> 0) and (p^[f^.RecLen] <> 10) and (p^[f^.RecLen] >= 32);
  FreeMem(p, 0);  r := CloseHandle(h);
end;
procedure Convert(f: PFile; path: PB);
var h, d: Int64; r, s, n: LongInt; p: PB; b: Byte; ok: Boolean;
begin
  r := DeleteFileA(@PathO);  r := MoveFileA(path, @PathO);
  h := XOpen(@PathO, False, 3);  d := XOpen(@PathD, True, 2);
  if (h <> -1) and (d <> -1) then begin
    GetMem(p, f^.RecLen + 2);  s := 0;  n := 0;
    while XRead(h, Int64(s) * (f^.RecLen + 1), p, f^.RecLen + 1) = f^.RecLen + 1 do begin
      if p^[0] = 42 then begin p^[f^.RecLen + 1] := 10; ok := XWrite(d, Int64(n) * (f^.RecLen + 1), At(p, 1), f^.RecLen + 1); Inc(n); end;
      Inc(s);
    end;
    FreeMem(p, 0);
  end;
  if h <> -1 then r := CloseHandle(h);
  if d <> -1 then r := CloseHandle(d);
end;
procedure Paths(n: LongInt);                              { TmpName -> NAME.DAT, NAME.IDX, NAME.OLD }
var i, e: LongInt;
  procedure Ext(p: PB; a, b, c: Byte);
  begin _Move(@TmpName, p, e); p^[e] := 46; p^[e + 1] := a; p^[e + 2] := b; p^[e + 3] := c; p^[e + 4] := 0; end;
begin
  e := n;  i := n - 1;
  while (i > 0) and (TmpName[i] <> 92) and (TmpName[i] <> 47) and (TmpName[i] <> 46) do Dec(i);
  if i > 0 then if (TmpName[i] = 46) and (TmpName[i - 1] <> 46) and (TmpName[i - 1] <> 92) and (TmpName[i - 1] <> 47) then e := i;
  Ext(@PathD, 68, 65, 84);  Ext(@PathI, 73, 68, 88);  Ext(@PathO, 79, 76, 68);
end;
procedure OpenError(f: PFile);
var r: LongInt;
begin
  r := GetLastError;
  if (r = 2) or (r = 3) then SetStat(f, 35) else if (r = 5) or (r = 32) then SetStat(f, 37) else SetStat(f, 30);
end;
procedure IxOpen(f: PFile; mode: LongInt);
var h, hx: Int64; x: PIx; k, r, got: LongInt; w: PB; same: Boolean;
begin
  if mode <> mOutput then begin
    h := XOpen(@PathD, False, 3);  r := 0;
    if h <> -1 then begin r := CloseHandle(h); r := 1; end;
    if r = 0 then begin
      if OldLayout(f, @PathI) then Convert(f, @PathI) else if OldLayout(f, @TmpName) then Convert(f, @TmpName);
    end
    else if OldLayout(f, @PathD) then begin
      hx := XOpen(@PathI, False, 3);
      if hx = -1 then Convert(f, @PathD) else r := CloseHandle(hx);
    end;
  end;
  k := 3;
  if mode = mOutput then k := 2;
  if (mode = mExtend) or ((mode = mIO) and (f^.Optional <> 0)) then k := 4;
  f^.Handle := XOpen(@PathD, mode <> mInput, k);
  if f^.Handle = -1 then begin
    OpenError(f);
    if (f^.Code = 35) and (mode = mInput) and (f^.Optional <> 0) then begin f^.Mode := mInput; f^.Eof := True; SetStat(f, 5); end;
    Exit;
  end;
  k := 4;  if mode = mOutput then k := 2;
  hx := XOpen(@PathI, True, k);
  if hx = -1 then if mode = mInput then hx := XOpen(@PathI, False, 3);
  if hx = -1 then begin OpenError(f); r := CloseHandle(f^.Handle); Exit; end;
  IxStart(f, hx);  x := f^.Ix;  w := x^.Work;
  if mode = mOutput then IxEmpty(f)
  else begin
    got := XRead(hx, 0, w, 176);
    if got = 0 then IxRebuild(f)
    else begin
      same := (got = 176) and (GetL(w, 0) = $36424F43) and (GetL(w, 4) = $31584934) and (GetL(w, 12) = f^.RecLen) and (GetL(w, 16) = f^.NKeys);
      if same then for k := 0 to f^.NKeys - 1 do
        if (GetL(w, 48 + k * 16) <> f^.Keys[k].Off) or (GetL(w, 52 + k * 16) <> f^.Keys[k].Len) or (GetL(w, 56 + k * 16) <> f^.Keys[k].Dup) then same := False;
      if not same then begin IxStop(f, False); r := CloseHandle(f^.Handle); SetStat(f, 39); Exit; end;
      x^.PSize := GetL(w, 8);  x^.Pages := GetL(w, 24);  x^.Slots := GetL(w, 28);  x^.FreeS := GetL(w, 32);  x^.Count := GetL(w, 36);
      x^.Seq := PI64(At(w, 40))^;
      for k := 0 to f^.NKeys - 1 do x^.Root[k] := GetL(w, 60 + k * 16);
      if (GetL(w, 20) <> 0) or (XSize(f^.Handle) <> Int64(x^.Slots) * (f^.RecLen + 1)) then IxRebuild(f);
    end;
  end;
  if f^.Code >= 10 then begin IxStop(f, False); r := CloseHandle(f^.Handle); Exit; end;
  f^.Mode := mode;  f^.Spot := 3;
  x^.HStamp := -1;
end;
{ remember where we are, and hand over the record }
procedure IxDeliver(f: PFile; k, pg, ix: LongInt);
var x: PIx; e: PB; s: LongInt;
begin
  x := f^.Ix;  e := IxEntry(f, k, pg, ix);
  _Move(e, x^.Cur, f^.Keys[k].Len + 8);  s := GetL(e, f^.Keys[k].Len + 8);
  f^.CurKey := k;  f^.Spot := 0;  f^.Eof := False;
  x^.HPage := pg;  x^.HIdx := ix;  x^.HStamp := x^.Changes;
  f^.LastRead := s;
  if DatRead(f, s, f^.Rec) then SetStat(f, 0) else SetStat(f, 30);
end;
{ Spot: 0 after the record Cur, 1 on the record START found (Cur), 3 before the first record, 4 after the last }
procedure IxStep(f: PFile; prev: Boolean);
var x: PIx; k, pg, ix: LongInt; p: PB;
begin
  x := f^.Ix;  k := f^.CurKey;
  if not prev then begin
    if f^.Spot = 4 then pg := 0
    else if f^.Spot = 3 then begin
      pg := x^.Root[k];  p := IxPage(f, pg, False);
      while p^[0] = 0 do begin pg := GetL(p, 16 + f^.Keys[k].Len + 8); p := IxPage(f, pg, False); end;
      ix := -1;
    end
    else if (f^.Spot = 0) and (x^.HStamp = x^.Changes) then begin pg := x^.HPage; ix := x^.HIdx; end
    else begin IxFind(f, k, x^.Cur, f^.Spot = 0, pg, ix); Dec(ix); end;
    if pg <> 0 then begin
      Inc(ix);  p := IxPage(f, pg, False);
      while ix >= GetL(p, 4) do begin pg := GetL(p, 8); ix := 0; if pg = 0 then Break; p := IxPage(f, pg, False); end;
    end;
    if pg = 0 then begin f^.Spot := 4; f^.Eof := True; end;
  end
  else begin
    if f^.Spot = 3 then pg := 0
    else if f^.Spot = 4 then IxFindBack(f, k, nil, False, pg, ix)
    else IxFindBack(f, k, x^.Cur, f^.Spot = 1, pg, ix);
    if pg = 0 then begin f^.Spot := 3; f^.Eof := False; end;
  end;
  if pg = 0 then begin f^.LastRead := -1; SetStat(f, 10); Exit; end;
  IxDeliver(f, k, pg, ix);
end;
procedure IxReadKey(f: PFile; k: LongInt);
var pg, ix: LongInt;
begin if IxHas(f, k, f^.Rec, pg, ix) then IxDeliver(f, k, pg, ix) else SetStat(f, 23); end;
procedure IxStartKey(f: PFile; k, how: LongInt);
var x: PIx; pg, ix, i, kl: LongInt; ok: Boolean;
begin
  x := f^.Ix;  kl := f^.Keys[k].Len;
  IxMake(f, k, f^.Rec, x^.Tgt, 0);
  if (how = 1) or (how = 4) then for i := 0 to 7 do x^.Tgt^[kl + i] := 255;      { behind all duplicates }
  if how <= 2 then IxFind(f, k, x^.Tgt, False, pg, ix) else IxFindBack(f, k, x^.Tgt, False, pg, ix);
  ok := pg <> 0;
  if ok and (how = 0) then ok := IxCmp(IxEntry(f, k, pg, ix), x^.Tgt, kl) = 0;
  if ok then begin _Move(IxEntry(f, k, pg, ix), x^.Cur, kl + 8); f^.CurKey := k; f^.Spot := 1; SetStat(f, 0); end else SetStat(f, 23);
end;
{ duplicate keys of the record in Rec, apart from record slot }
var HasDup: Boolean;                                      { an alternate key WITH DUPLICATES is there already: status 02 }
function DupKey(f: PFile; slot: LongInt): Boolean;
var k, pg, ix: LongInt;
begin
  DupKey := False;  HasDup := False;
  for k := 0 to f^.NKeys - 1 do if IxHas(f, k, f^.Rec, pg, ix) then
    if IxSlot(f, k, pg, ix) <> slot then if f^.Keys[k].Dup = 0 then DupKey := True else HasDup := True;
end;
procedure IxWrite(f: PFile);
var x: PIx; pg, ix, s, k: LongInt;
begin
  x := f^.Ix;
  if f^.Access = 0 then begin
    IxFindBack(f, 0, nil, False, pg, ix);
    if pg <> 0 then if IxCmp(At(f^.Rec, f^.Keys[0].Off), IxEntry(f, 0, pg, ix), f^.Keys[0].Len) <= 0 then begin SetStat(f, 21); Exit; end;
  end;
  if DupKey(f, -1) then begin SetStat(f, 22); Exit; end;
  if HasDup then SetStat(f, 2);
  IxTouch(f);
  s := x^.Slots;
  if x^.FreeS > 0 then begin s := x^.FreeS - 1; if DatRead(f, s, x^.Old) then x^.FreeS := GetL(x^.Old, 0) else x^.FreeS := 0; end
  else Inc(x^.Slots);
  DatWrite(f, s, f^.Rec, 10);
  for k := 0 to f^.NKeys - 1 do IxAdd(f, k, f^.Rec, s);
  Inc(x^.Count);
end;
procedure IxRewrite(f: PFile; s: LongInt);
var x: PIx; k: LongInt;
  function Changed(k: LongInt): Boolean;
  begin Changed := IxCmp(At(f^.Rec, f^.Keys[k].Off), At(x^.Old, f^.Keys[k].Off), f^.Keys[k].Len) <> 0; end;
begin
  x := f^.Ix;
  if not DatRead(f, s, x^.Old) then begin SetStat(f, 30); Exit; end;
  if (f^.Access = 0) and Changed(0) then begin SetStat(f, 21); Exit; end;
  if DupKey(f, s) then begin SetStat(f, 22); Exit; end;
  for k := 1 to f^.NKeys - 1 do if Changed(k) then begin
    IxTouch(f);  IxDel(f, k, x^.Old, s);  IxAdd(f, k, f^.Rec, s);
    if (f^.Keys[k].Dup <> 0) and HasDup then SetStat(f, 2);
  end;
  DatWrite(f, s, f^.Rec, 10);
end;
procedure IxDelete(f: PFile; s: LongInt);
var x: PIx; k: LongInt;
begin
  x := f^.Ix;
  if not DatRead(f, s, x^.Old) then begin SetStat(f, 30); Exit; end;
  IxTouch(f);
  for k := 0 to f^.NKeys - 1 do IxDel(f, k, x^.Old, s);
  if f^.RecLen >= 4 then begin PutL(x^.Old, 0, x^.FreeS); x^.FreeS := s + 1; end;
  DatWrite(f, s, x^.Old, 0);
  Dec(x^.Count);
end;

{ files that are still open when the program ends }
var OpenFiles: PFile;  OldExit: Pointer;  ExitSet: Boolean;
procedure CB_Close(f: PFile);
var r: LongInt;
begin
  if f^.Mode = mClosed then begin SetStat(f, 42); Exit; end;
  SetStat(f, 0);
  if (f^.Org <= orgLine) and ((f^.Mode = mOutput) or (f^.Mode = mExtend)) then FFlush(f);
  if f^.Org = orgRel then FreeKeyed(f);
  if f^.Org = orgIdx then IxStop(f, True);
  if f^.Handle <> -1 then r := CloseHandle(f^.Handle);
  f^.Mode := mClosed;
end;
procedure CloseAll;
var f: PFile;
begin
  ExitProc := OldExit;  f := OpenFiles;
  while f <> nil do begin f^.Status := nil; if f^.Mode <> mClosed then CB_Close(f); f := f^.Next; end;
end;
procedure CB_Open(f: PFile; mode: LongInt);
var n, r, disp: LongInt; acc: Int64;
begin
  if f^.Mode <> mClosed then begin SetStat(f, 41); Exit; end;
  n := f^.NameLen;
  while (n > 0) and ((f^.Name^[n - 1] = 32) or (f^.Name^[n - 1] = 0)) do Dec(n);
  if n = 0 then begin SetStat(f, 31); Exit; end;
  if n > 519 then n := 519;
  _Move(f^.Name, @TmpName, n);  TmpName[n] := 0;
  if not ExitSet then begin ExitSet := True; OldExit := ExitProc; ExitProc := @CloseAll; end;
  if not f^.Listed then begin f^.Listed := True; f^.Next := OpenFiles; OpenFiles := f; end;
  if f^.Org = orgIdx then begin
    f^.Eof := False;  f^.LastRead := -1;  f^.CurKey := 0;  f^.Handle := -1;  f^.Ix := nil;
    SetStat(f, 0);  Paths(n);  IxOpen(f, mode);  Exit;
  end;
  acc := $0C0000000;  disp := 3;
  if mode = mInput then acc := $080000000;
  if mode = mOutput then begin disp := 2; if f^.Org <= orgLine then acc := $40000000; end;
  if mode = mExtend then begin disp := 4; if f^.Org <= orgLine then acc := $40000000; end;
  if (mode = mIO) and (f^.Optional <> 0) then disp := 4;
  f^.Handle := CreateFileA(@TmpName, acc, 1, nil, disp, 128, 0);
  f^.Eof := False;  f^.BPos := 0;  f^.BLen := 0;  f^.FPos := 0;  f^.LastRead := -1;  f^.CurKey := 0;  f^.CurPos := 0;  f^.Spot := 2;
  if f^.Handle = -1 then begin
    r := GetLastError;
    if (r = 2) or (r = 3) then begin
      if (mode = mInput) and (f^.Optional <> 0) then begin f^.Mode := mInput; f^.Eof := True; SetStat(f, 5); Exit; end;
      SetStat(f, 35);
    end
    else if (r = 5) or (r = 32) then SetStat(f, 37) else SetStat(f, 30);
    Exit;
  end;
  if f^.Buf = nil then GetMem(f^.Buf, BufSize);
  f^.Mode := mode;
  SetStat(f, 0);
  if f^.Org >= orgRel then begin
    f^.Cap := 0;  f^.Slots := 0;
    if mode <> mOutput then LoadKeyed(f);
    if mode = mExtend then f^.CurPos := f^.Slots;
  end
  else if mode = mExtend then r := SetFilePointerEx(f^.Handle, 0, nil, 2);
end;
procedure Deliver(f: PFile; slot: LongInt);
var b: Boolean;
begin
  _Move(f^.Recs^[slot], f^.Rec, f^.RecLen);
  f^.LastRead := slot;
  if (f^.Org = orgRel) and (f^.RelKey <> nil) then b := CB_PutInt(slot + 1, 0, f^.RelKey, f^.RelDesc, 0);
  SetStat(f, 0);
end;
procedure Back(f: PFile);                                 { to the record before the last one }
begin
  if f^.Spot = 0 then f^.CurPos := f^.CurPos - 2 else if f^.Spot = 2 then Dec(f^.CurPos);
  if f^.Org = orgRel then if f^.CurPos >= f^.Slots then f^.CurPos := f^.Slots - 1;
end;
procedure CB_ReadNext(f: PFile; prev: Boolean);
var c, n: LongInt; b: Boolean;
begin
  if f^.Mode = mClosed then begin SetStat(f, 47); Exit; end;
  if (f^.Mode <> mInput) and (f^.Mode <> mIO) then begin SetStat(f, 47); Exit; end;
  if f^.Eof and not prev then begin if f^.Code = 10 then SetStat(f, 46) else SetStat(f, 10); f^.LastRead := -1; Exit; end;
  if f^.Org = orgIdx then begin if f^.Ix = nil then SetStat(f, 10) else IxStep(f, prev); Exit; end;
  if f^.Org = orgRel then begin
    if prev then begin
      Back(f);  f^.Eof := False;
      while f^.CurPos >= 0 do if f^.Live^[f^.CurPos] = 0 then Dec(f^.CurPos) else Break;
      if f^.CurPos < 0 then begin f^.CurPos := 0; f^.Spot := 2; f^.LastRead := -1; SetStat(f, 10); Exit; end;
    end;
    while (f^.CurPos < f^.Slots) and (f^.Live^[f^.CurPos] = 0) do Inc(f^.CurPos);
    if f^.CurPos >= f^.Slots then begin f^.Eof := True; f^.Spot := 2; f^.LastRead := -1; SetStat(f, 10); Exit; end;
    c := f^.CurPos;  Inc(f^.CurPos);  f^.Spot := 0;
    Deliver(f, c);  Exit;
  end;
  c := FGetC(f);
  if c < 0 then begin f^.Eof := True; f^.LastRead := -1; SetStat(f, 10); Exit; end;
  n := 0;
  if f^.Org = orgLine then begin
    while (c >= 0) and (c <> 10) do begin
      if c <> 13 then begin if n < f^.RecLen then f^.Rec^[n] := c; Inc(n); end;
      c := FGetC(f);
    end;
    if n < f^.RecLen then _Fill(At(f^.Rec, n), f^.RecLen - n, 32) else n := f^.RecLen;
  end
  else begin
    while c >= 0 do begin
      f^.Rec^[n] := c;  Inc(n);
      if n = f^.RecLen then Break;
      c := FGetC(f);
    end;
    if n < f^.RecLen then _Fill(At(f^.Rec, n), f^.RecLen - n, 32);
    Inc(f^.LastRead);
  end;
  if f^.VarLen <> nil then b := CB_PutInt(n, 0, f^.VarLen, f^.VarDesc, 0);
  SetStat(f, 0);
end;
function RelNo(f: PFile): Int64;
begin if f^.RelKey = nil then RelNo := 0 else RelNo := CB_GetInt(f^.RelKey, f^.RelDesc); end;
procedure CB_ReadKey(f: PFile; k: LongInt);
var p: LongInt; n: Int64;
begin
  if (f^.Mode <> mInput) and (f^.Mode <> mIO) then begin SetStat(f, 47); Exit; end;
  f^.LastRead := -1;
  if f^.Org = orgRel then begin
    n := RelNo(f);
    if (n < 1) or (n > f^.Slots) then begin SetStat(f, 23); Exit; end;
    if f^.Live^[n - 1] = 0 then begin SetStat(f, 23); Exit; end;
    f^.CurPos := n;  f^.Spot := 0;  f^.Eof := False;
    Deliver(f, n - 1);  Exit;
  end;
  if f^.Ix = nil then SetStat(f, 23) else IxReadKey(f, k);
end;
{ how: 0 =, 1 >, 2 >=, 3 <, 4 <= }
procedure CB_Start(f: PFile; k, how: LongInt);
var n: Int64; ok: Boolean;
begin
  if (f^.Mode <> mInput) and (f^.Mode <> mIO) then begin SetStat(f, 47); Exit; end;
  f^.Eof := False;
  if f^.Org = orgRel then begin
    n := RelNo(f) - 1;
    if how = 1 then Inc(n);
    if how = 3 then Dec(n);
    if how <= 2 then begin
      if n < 0 then n := 0;
      if how > 0 then while (n < f^.Slots) and (f^.Live^[n] = 0) do Inc(n);
    end
    else while (n >= 0) and ((n >= f^.Slots) or (f^.Live^[n] = 0)) do Dec(n);
    ok := (n >= 0) and (n < f^.Slots);
    if ok then ok := f^.Live^[n] <> 0;
    if ok then begin f^.CurPos := n; f^.Spot := 1; SetStat(f, 0); end else SetStat(f, 23);
    Exit;
  end;
  if f^.Ix = nil then SetStat(f, 23) else IxStartKey(f, k, how);
end;
procedure NewSlot(f: PFile; slot: LongInt);
var i, old: LongInt; r: PB;
begin
  old := f^.Slots;
  Grow(f, slot + 1);
  if slot >= f^.Slots then f^.Slots := slot + 1;
  for i := old to slot do if f^.Recs^[i] = nil then begin
    GetMem(r, f^.RecLen);  _Fill(r, f^.RecLen, 32);  f^.Recs^[i] := r;  f^.Live^[i] := 0;
    if i < slot then PutSlot(f, i);
  end;
  _Move(f^.Rec, f^.Recs^[slot], f^.RecLen);
  f^.Live^[slot] := 1;
  PutSlot(f, slot);
end;
{ adv: -1 plain, otherwise lines to advance; 1000 = page. before: write first, then advance }
procedure CB_Write(f: PFile; rec: PB; len, adv: LongInt; before: Boolean);
var n, i: LongInt; k: Int64; crlf: array[0..1] of Byte; b: Boolean;
  procedure Advance;
  var q: LongInt; ff: Byte;
  begin
    if adv = 1000 then begin ff := 12; FPut(f, @ff, 1); end
    else for q := 1 to adv do FPut(f, @crlf, 2);
  end;
begin
  if f^.Mode = mClosed then begin SetStat(f, 48); Exit; end;
  if (f^.Mode = mInput) or ((f^.Mode = mIO) and ((f^.Org <= orgLine) or (f^.Access = 0))) then begin SetStat(f, 48); Exit; end;
  SetStat(f, 0);
  crlf[0] := 13;  crlf[1] := 10;
  if rec <> f^.Rec then _Move(rec, f^.Rec, len);
  case f^.Org of
    orgLine: begin
      n := len;
      while (n > 0) and (rec^[n - 1] = 32) do Dec(n);
      if adv < 0 then begin FPut(f, rec, n); FPut(f, @crlf, 2); end
      else if before then begin FPut(f, rec, n); Advance; end
      else begin Advance; FPut(f, rec, n); end;
    end;
    orgSeq:
      if adv < 0 then begin
        FPut(f, rec, len);
        i := 32;  while len < f^.MinLen do begin FPut(f, @i, 1); Inc(len); end;
      end
      else begin n := len; if before then begin FPut(f, rec, n); Advance; end else begin Advance; FPut(f, rec, n); end; end;
    orgRel: begin
      if f^.Access = 0 then k := f^.CurPos + 1 else k := RelNo(f);
      if k < 1 then begin SetStat(f, 24); Exit; end;
      if k <= f^.Slots then if f^.Live^[k - 1] <> 0 then begin SetStat(f, 22); Exit; end;
      NewSlot(f, k - 1);
      if f^.Access = 0 then begin f^.CurPos := k; if f^.RelKey <> nil then b := CB_PutInt(k, 0, f^.RelKey, f^.RelDesc, 0); end;
    end;
    orgIdx: IxWrite(f);
  end;
end;
function Target(f: PFile): LongInt;                       { the slot REWRITE and DELETE work on }
var pg, ix: LongInt; n: Int64;
begin
  Target := -1;
  if f^.Mode <> mIO then begin SetStat(f, 49); Exit; end;
  if f^.Access = 0 then begin if f^.LastRead < 0 then SetStat(f, 43) else Target := f^.LastRead; Exit; end;
  if f^.Org = orgRel then begin
    n := RelNo(f);
    if (n >= 1) and (n <= f^.Slots) then if f^.Live^[n - 1] <> 0 then begin Target := n - 1; Exit; end;
  end
  else begin
    if IxHas(f, 0, f^.Rec, pg, ix) then begin Target := IxSlot(f, 0, pg, ix); Exit; end;
  end;
  SetStat(f, 23);
end;
procedure CB_Rewrite(f: PFile; rec: PB; len: LongInt);
var s, n: LongInt; at: Int64;
begin
  if rec <> f^.Rec then _Move(rec, f^.Rec, len);
  if f^.Org = orgSeq then begin
    if f^.Mode <> mIO then begin SetStat(f, 49); Exit; end;
    if (f^.LastRead < 0) or f^.Eof then begin SetStat(f, 43); Exit; end;
    at := f^.FPos + f^.BLen;
    FSeek(f, Int64(f^.LastRead) * f^.RecLen);
    SetStat(f, 0);
    if WriteFile(f^.Handle, rec, f^.RecLen, @n, nil) = 0 then SetStat(f, 30);
    FSeek(f, at);
    { keep what is buffered in step }
    at := Int64(f^.LastRead) * f^.RecLen - f^.FPos;
    for n := 0 to f^.RecLen - 1 do if (at + n >= 0) and (at + n < f^.BLen) then f^.Buf^[at + n] := rec^[n];
    Exit;
  end;
  if f^.Org = orgLine then begin SetStat(f, 30); Exit; end;
  s := Target(f);
  if s < 0 then Exit;
  SetStat(f, 0);
  if f^.Org = orgIdx then begin IxRewrite(f, s); Exit; end;
  _Move(f^.Rec, f^.Recs^[s], f^.RecLen);
  PutSlot(f, s);
end;
procedure CB_Delete(f: PFile);
var s: LongInt;
begin
  s := Target(f);
  if s < 0 then Exit;
  SetStat(f, 0);
  f^.LastRead := -1;
  if f^.Org = orgIdx then begin IxDelete(f, s); Exit; end;
  f^.Live^[s] := 0;
  PutSlot(f, s);
end;

{ --------------------------------------------------------------- SORT ---- }
type
  TSKey = record Off: LongInt; Desc: LongInt; D: PDesc; end;
  PSKeys = ^TSKeys;  TSKeys = array[0..63] of TSKey;
var
  SoRecs, SoTmp: PPtrs;  SoN, SoCap, SoLen, SoPos, SoNK: LongInt;  SoKeys: PSKeys;
procedure CB_SortBegin(len: LongInt; keys: PSKeys; nk: LongInt);
begin SoLen := len; SoN := 0; SoPos := 0; SoKeys := keys; SoNK := nk; end;
procedure CB_SortAdd(p: PB);
var r: PB; q: PPtrs; n: LongInt;
begin
  if SoN = SoCap then begin
    n := SoCap * 2;  if n < 256 then n := 256;
    GetMem(q, Int64(n) * 8);
    if SoCap > 0 then begin _Move(SoRecs, q, Int64(SoN) * 8); FreeMem(SoRecs, 0); end;
    SoRecs := q;  SoCap := n;
  end;
  GetMem(r, SoLen);  _Move(p, r, SoLen);
  SoRecs^[SoN] := r;  Inc(SoN);
end;
function SoCmp(a, b: PB): LongInt;
var i, c, o: LongInt; d: PDesc;
begin
  SoCmp := 0;
  for i := 0 to SoNK - 1 do begin
    o := SoKeys^[i].Off;  d := SoKeys^[i].D;
    if IsNum(d^.Kind) then c := CB_Cmp(At(a, o), d^.Size, d, At(b, o), d^.Size, d)
    else c := CB_CmpStr(At(a, o), d^.Size, At(b, o), d^.Size);
    if SoKeys^[i].Desc <> 0 then c := -c;
    if c <> 0 then begin SoCmp := c; Exit; end;
  end;
end;
procedure SoMerge(lo, hi: LongInt);                       { stable merge sort of lo..hi-1 }
var m, i, j, k: LongInt;
begin
  if hi - lo < 2 then Exit;
  m := (lo + hi) div 2;
  SoMerge(lo, m);  SoMerge(m, hi);
  i := lo;  j := m;
  for k := lo to hi - 1 do
    if j >= hi then begin SoTmp^[k] := SoRecs^[i]; Inc(i); end
    else if i >= m then begin SoTmp^[k] := SoRecs^[j]; Inc(j); end
    else if SoCmp(SoRecs^[i], SoRecs^[j]) <= 0 then begin SoTmp^[k] := SoRecs^[i]; Inc(i); end
    else begin SoTmp^[k] := SoRecs^[j]; Inc(j); end;
  for k := lo to hi - 1 do SoRecs^[k] := SoTmp^[k];
end;
procedure CB_SortRun;
begin
  if SoN < 2 then Exit;
  GetMem(SoTmp, Int64(SoN) * 8);
  SoMerge(0, SoN);
  FreeMem(SoTmp, 0);
end;
function CB_SortNext(p: PB): Boolean;                     { False at the end }
begin
  CB_SortNext := False;
  if SoPos >= SoN then Exit;
  _Move(SoRecs^[SoPos], p, SoLen);
  FreeMem(SoRecs^[SoPos], 0);
  Inc(SoPos);
  CB_SortNext := True;
end;
procedure CB_SortUsing(f: PFile; line: LongInt);
begin
  CB_Open(f, mInput);  CB_FCheck(f, line);
  if f^.Code < 10 then begin
    repeat
      CB_ReadNext(f, False);
      if f^.Code = 0 then CB_SortAdd(f^.Rec);
    until f^.Code <> 0;
    CB_Close(f);
  end;
end;
procedure CB_SortGiving(f: PFile; line: LongInt);
var i: LongInt;
begin
  CB_Open(f, mOutput);  CB_FCheck(f, line);
  for i := 0 to SoN - 1 do begin
    _Move(SoRecs^[i], f^.Rec, SoLen);
    CB_Write(f, f^.Rec, SoLen, -1, False);
  end;
  CB_Close(f);
end;
procedure CB_SortTable(p: PB; len, n: LongInt; keys: PSKeys; nk: LongInt);
var i: LongInt; b: Boolean;
begin
  CB_SortBegin(len, keys, nk);
  for i := 0 to n - 1 do CB_SortAdd(At(p, Int64(i) * len));
  CB_SortRun;
  for i := 0 to n - 1 do b := CB_SortNext(At(p, Int64(i) * len));
end;

procedure CB_Sleep(n: Int64);
begin _Flush(Output); Sleep(n); end;
function CB_CallMissing(p: PB; n, line: LongInt): Pointer;
var s: string;
begin
  s := '';  while (n > 0) and (p^[n - 1] = 32) do Dec(n);
  if n > 60 then n := 60;
  s[0] := Chr(n);  _Move(p, @s[1], n);
  Fatal('CALL: there is no program named ' + s, line);
  CB_CallMissing := nil;
end;

begin
  CB_Init;
  CB_Stop;
end.
