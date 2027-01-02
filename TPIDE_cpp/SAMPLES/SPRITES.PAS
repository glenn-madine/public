unit Sprites;     { Objects with virtual methods, used by BOUNCE.PAS }

interface

uses Crt;

const
  MaxX = 78;
  MaxY = 22;

type
  PSprite = ^TSprite;
  TSprite = object
    X, Y, DX, DY, Color: Integer;
    constructor Init(AX, AY, ADX, ADY, AColor: Integer);
    destructor Done; virtual;
    function Width: Integer; virtual;
    function Height: Integer; virtual;
    procedure Paint(Visible: Boolean); virtual;
    procedure Step;
  end;

  PLabel = ^TLabel;
  TLabel = object(TSprite)
    Text: string[30];
    constructor Init(AX, AY, ADX, ADY, AColor: Integer; AText: string);
    function Width: Integer; virtual;
    procedure Paint(Visible: Boolean); virtual;
  end;

  PBox = ^TBox;
  TBox = object(TLabel)
    function Width: Integer; virtual;
    function Height: Integer; virtual;
    procedure Paint(Visible: Boolean); virtual;
  end;

var
  Alive: Integer;      { sprites not yet disposed of }

implementation

function Fill(C: Char; N: Integer): string;
var
  S: string;
begin
  S := '';
  while Length(S) < N do S := S + C;
  Fill := S;
end;

{ ---- TSprite ---- }

constructor TSprite.Init(AX, AY, ADX, ADY, AColor: Integer);
begin
  X := AX;  Y := AY;  DX := ADX;  DY := ADY;  Color := AColor;
  Inc(Alive);
end;

destructor TSprite.Done;
begin
  Paint(False);
  Dec(Alive);
end;

function TSprite.Width: Integer;
begin
  Width := 1;
end;

function TSprite.Height: Integer;
begin
  Height := 1;
end;

procedure TSprite.Paint(Visible: Boolean);
begin
  GotoXY(X, Y);
  TextColor(Color);
  if Visible then Write(#219) else Write(' ');
end;

procedure TSprite.Step;     { not virtual, but calls virtual methods }
begin
  Paint(False);
  if (X + DX < 1) or (X + DX + Width - 1 > MaxX) then DX := -DX;
  if (Y + DY < 1) or (Y + DY + Height - 1 > MaxY) then DY := -DY;
  Inc(X, DX);
  Inc(Y, DY);
  Paint(True);
end;

{ ---- TLabel ---- }

constructor TLabel.Init(AX, AY, ADX, ADY, AColor: Integer; AText: string);
begin
  inherited Init(AX, AY, ADX, ADY, AColor);
  Text := AText;
end;

function TLabel.Width: Integer;
begin
  Width := Length(Text);
end;

procedure TLabel.Paint(Visible: Boolean);
begin
  GotoXY(X, Y);
  TextColor(Color);
  if Visible then Write(Text) else Write(Fill(' ', Width));
end;

{ ---- TBox ---- }

function TBox.Width: Integer;
begin
  Width := inherited Width + 4;
end;

function TBox.Height: Integer;
begin
  Height := 3;
end;

procedure TBox.Paint(Visible: Boolean);
var
  I: Integer;
begin
  TextColor(Color);
  if Visible then begin
    GotoXY(X, Y);      Write(#201, Fill(#205, Width - 2), #187);
    GotoXY(X, Y + 1);  Write(#186, ' ', Text, ' ', #186);
    GotoXY(X, Y + 2);  Write(#200, Fill(#205, Width - 2), #188);
  end
  else
    for I := 0 to 2 do begin
      GotoXY(X, Y + I);
      Write(Fill(' ', Width));
    end;
end;

begin
  Alive := 0;
end.
