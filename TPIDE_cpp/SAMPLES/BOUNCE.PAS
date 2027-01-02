program Bounce;   { Units and objects: each sprite paints itself. Any key quits. }
uses Crt, Sprites;
const
  Count = 5;
var
  Sprite: array[1..Count] of PSprite;
  I: Integer;
begin
  TextBackground(Black);
  ClrScr;
  Sprite[1] := New(PLabel, Init(5, 4, 1, 1, Yellow, 'Turbo Pascal'));
  Sprite[2] := New(PBox, Init(30, 10, -1, 1, LightCyan, 'virtual methods'));
  Sprite[3] := New(PSprite, Init(60, 15, 2, -1, LightRed));
  Sprite[4] := New(PBox, Init(12, 15, 1, -1, LightGreen, 'x64'));
  Sprite[5] := New(PLabel, Init(50, 2, -2, 1, LightMagenta, 'MASM'));
  repeat
    for I := 1 to Count do Sprite[I]^.Step;
    Delay(70);
  until KeyPressed;
  for I := 1 to Count do Dispose(Sprite[I], Done);
  NormVideo;
  GotoXY(1, 1);
  WriteLn('Sprites still alive: ', Sprites.Alive);
end.
