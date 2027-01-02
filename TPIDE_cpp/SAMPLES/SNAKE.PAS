program Snake;    { Arrow keys to steer, Esc to quit. Uses the Crt unit. }
uses Crt;
const
  W = 60;  H = 20;  MaxLen = 500;
type
  TPoint = record X, Y: Integer; end;
  TDir = (Up, Down, Left, Right);
var
  Body: array[1..MaxLen] of TPoint;
  Len, Score, Speed: Integer;
  Dir: TDir;
  Food, Head: TPoint;
  Dead: Boolean;
  Key: Char;

procedure Plot(P: TPoint; C: Char; Color: Integer);
begin
  GotoXY(P.X + 1, P.Y + 1);
  TextColor(Color);
  Write(C);
end;

function OnSnake(P: TPoint): Boolean;
var
  I: Integer;
begin
  OnSnake := False;
  for I := 1 to Len do
    if (Body[I].X = P.X) and (Body[I].Y = P.Y) then OnSnake := True;
end;

procedure PlaceFood;
begin
  repeat
    Food.X := Random(W) + 1;
    Food.Y := Random(H) + 1;
  until not OnSnake(Food);
  Plot(Food, '*', LightRed);
end;

procedure DrawFrame;
var
  I: Integer;
begin
  TextColor(LightBlue);
  GotoXY(1, 1);
  Write(#201);
  for I := 1 to W do Write(#205);
  Write(#187);
  for I := 2 to H + 1 do begin
    GotoXY(1, I);      Write(#186);
    GotoXY(W + 2, I);  Write(#186);
  end;
  GotoXY(1, H + 2);
  Write(#200);
  for I := 1 to W do Write(#205);
  Write(#188);
end;

procedure ShowScore;
begin
  GotoXY(1, H + 3);
  TextColor(White);
  Write(' Score: ', Score, '   ');
end;

procedure Steer(D, Opposite: TDir);
begin
  if Dir <> Opposite then Dir := D;
end;

var
  I: Integer;
begin
  Randomize;
  TextBackground(Black);
  ClrScr;
  DrawFrame;
  Len := 4;  Score := 0;  Speed := 120;  Dir := Right;  Dead := False;
  for I := 1 to Len do begin
    Body[I].X := 12 - I;
    Body[I].Y := H div 2;
    Plot(Body[I], #219, LightGreen);
  end;
  PlaceFood;
  ShowScore;
  repeat
    Delay(Speed);
    if KeyPressed then begin
      Key := ReadKey;
      if Key = #27 then Dead := True
      else if Key = #0 then
        case ReadKey of
          #72: Steer(Up, Down);
          #80: Steer(Down, Up);
          #75: Steer(Left, Right);
          #77: Steer(Right, Left);
        end;
    end;
    Head := Body[1];
    case Dir of
      Up:    Dec(Head.Y);
      Down:  Inc(Head.Y);
      Left:  Dec(Head.X);
      Right: Inc(Head.X);
    end;
    if (Head.X < 1) or (Head.X > W) or (Head.Y < 1) or (Head.Y > H) or OnSnake(Head) then
      Dead := True;
    if not Dead then begin
      if (Head.X = Food.X) and (Head.Y = Food.Y) then begin
        if Len < MaxLen then Inc(Len);
        Inc(Score, 10);
        if Speed > 50 then Dec(Speed, 4);
      end
      else Plot(Body[Len], ' ', Black);
      for I := Len downto 2 do Body[I] := Body[I - 1];
      Body[1] := Head;
      Plot(Body[2], #219, Green);
      Plot(Head, #219, LightGreen);
      if (Head.X = Food.X) and (Head.Y = Food.Y) then PlaceFood;
      ShowScore;
    end;
  until Dead;
  GotoXY(1, H + 4);
  NormVideo;
  WriteLn(' Game over. Final score: ', Score);
end.
