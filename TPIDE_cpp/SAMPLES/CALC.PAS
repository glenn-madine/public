program Calc;     { Recursive-descent calculator: nested functions, sets, reals }
var
  Line: string;

function Evaluate(S: string; var ErrPos: Integer): Real;
var
  P: Integer;

  function Ch: Char;
  begin
    while (P <= Length(S)) and (S[P] = ' ') do Inc(P);
    if P <= Length(S) then Ch := S[P] else Ch := #0;
  end;

  procedure Fail;
  begin
    if ErrPos = 0 then ErrPos := P;
  end;

  function Expression: Real; forward;

  function Factor: Real;
  var
    Num: string;
    Code: Integer;
    V: Real;
  begin
    Factor := 0;
    case Ch of
      '0'..'9', '.':
        begin
          Num := '';
          while (P <= Length(S)) and (S[P] in ['0'..'9', '.']) do begin
            Num := Num + S[P];
            Inc(P);
          end;
          Val(Num, V, Code);
          if Code <> 0 then Fail;
          Factor := V;
        end;
      '(':
        begin
          Inc(P);
          Factor := Expression;
          if Ch = ')' then Inc(P) else Fail;
        end;
      '-':
        begin
          Inc(P);
          Factor := -Factor;
        end;
    else
      Fail;
    end;
  end;

  function Term: Real;
  var
    V, D: Real;
  begin
    V := Factor;
    while (Ch in ['*', '/']) and (ErrPos = 0) do
      if Ch = '*' then begin
        Inc(P);
        V := V * Factor;
      end
      else begin
        Inc(P);
        D := Factor;
        if D = 0 then Fail else V := V / D;
      end;
    Term := V;
  end;

  function Expression;
  var
    V: Real;
  begin
    V := Term;
    while (Ch in ['+', '-']) and (ErrPos = 0) do
      if Ch = '+' then begin Inc(P); V := V + Term; end
      else begin Inc(P); V := V - Term; end;
    Expression := V;
  end;

var
  R: Real;
begin
  P := 1;
  ErrPos := 0;
  R := Expression;
  if Ch <> #0 then Fail;
  Evaluate := R;
end;

var
  Answer: Real;
  E: Integer;
begin
  WriteLn('Type an expression such as  2 * (3 + 4) / 7.  Press Enter alone to quit.');
  repeat
    Write('> ');
    ReadLn(Line);
    if Line <> '' then begin
      Answer := Evaluate(Line, E);
      if E <> 0 then WriteLn('^':E + 2, ' error here')
      else WriteLn('= ', Answer:0:6);
    end;
  until Line = '';
end.
