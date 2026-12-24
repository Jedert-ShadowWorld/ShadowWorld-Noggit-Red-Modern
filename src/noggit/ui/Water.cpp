// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include <noggit/DBC.h>
#include <noggit/MapHeaders.h>
#include <noggit/ui/Checkbox.hpp>
#include <noggit/ui/pushbutton.hpp>
#include <noggit/ui/Water.h>
#include <noggit/unsigned_int_property.hpp>
#include <noggit/World.h>

#include <QtWidgets/QButtonGroup>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDoubleSpinBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QRadioButton>

namespace Noggit
{
  namespace Ui
  {
    namespace
    {
      bool modern_liquid_fallback_mode()
      {
        return gLiquidTypeDB.getRecordCount() == 0;
      }

      char const* modern_liquid_name(int liquid_id)
      {
        switch (liquid_id)
        {
        case 1: return "Water";
        case 2: return "Ocean";
        case 3: return "Magma";
        case 4: return "Slime";
        case 5: return "Slow Water";
        case 6: return "Slow Ocean";
        default: return "Modern Liquid";
        }
      }

      int liquid_basic_type_for_ui(int liquid_id)
      {
        if (!modern_liquid_fallback_mode())
          return LiquidTypeDB::getLiquidType(liquid_id);

        switch (liquid_id)
        {
        case 2:
        case 6:
          return liquid_basic_types_ocean;
        case 3:
          return liquid_basic_types_magma;
        case 4:
          return liquid_basic_types_slime;
        default:
          return liquid_basic_types_water;
        }
      }

      std::string liquid_name_for_ui(int liquid_id)
      {
        if (modern_liquid_fallback_mode())
          return modern_liquid_name(liquid_id);

        return LiquidTypeDB::getLiquidName(liquid_id);
      }
    }

    water::water ( unsigned_int_property* current_layer
                 , BoolToggleProperty* display_all_layers
                 , QWidget* parent
                 )
      : QWidget (parent)
      , _liquid_id(5)
      , _liquid_type(liquid_basic_types_water)
      , _radius(10.0f)
      , _angle(10.0f)
      , _orientation(0.0f)
      , _locked(false)
      , _angled_mode(false)
      , _override_liquid_id(true)
      , _override_height(true)
      , _opacity_mode(auto_opacity)
      , _custom_opacity_factor(RIVER_OPACITY_VALUE)
      , _lock_pos(glm::vec3(0.0f, 0.0f, 0.0f))
      , tile(0, 0)
    {
      setMinimumWidth(250);
      // setMaximumWidth(250);

      auto layout (new QFormLayout (this));

      auto brush_group(new QGroupBox(QObject::tr("Brush"), this));
      auto brush_layout (new QFormLayout (brush_group));

      _radius_spin = new QDoubleSpinBox (this);
      _radius_spin->setRange (0.f, 1000.f);
      connect ( _radius_spin, qOverload<double> (&QDoubleSpinBox::valueChanged)
              , [&] (float f) { _radius = f; }
              );
      _radius_spin->setValue(_radius);
      brush_layout->addRow (QObject::tr("Radius"), _radius_spin);

      waterType = new QComboBox(this);

      if (modern_liquid_fallback_mode())
      {
        // Shadowlands/modern clients do not expose the legacy LiquidType.dbc,
        // which previously left this combo box empty.  Keep the editor usable
        // with the well-known basic MH2O liquid IDs until the DB2 bridge is in
        // place.  The selected ID is passed unchanged into World::paintLiquid.
        for (int liquid_id = 1; liquid_id <= 6; ++liquid_id)
        {
          std::stringstream ss;
          ss << liquid_id << "-" << modern_liquid_name(liquid_id);
          waterType->addItem(QString::fromUtf8(ss.str().c_str()), QVariant(liquid_id));
        }
      }
      else
      {
        for (DBCFile::Iterator i = gLiquidTypeDB.begin(); i != gLiquidTypeDB.end(); ++i)
        {
          int liquid_id = i->getInt(LiquidTypeDB::ID);

          // filter WMO liquids
          if (liquid_id == LIQUID_WMO_Water || liquid_id == LIQUID_WMO_Ocean || liquid_id == LIQUID_WMO_Water_Interior
              || liquid_id == LIQUID_WMO_Magma || liquid_id == LIQUID_WMO_Slime)
              continue;

          std::stringstream ss;
          ss << liquid_id << "-" << LiquidTypeDB::getLiquidName(liquid_id);
          waterType->addItem (QString::fromUtf8(ss.str().c_str()), QVariant (liquid_id));
        }
      }

      connect (waterType, qOverload<int> (&QComboBox::currentIndexChanged)
              , [&]
                {
                  if (waterType->currentIndex() < 0)
                    return;

                  changeWaterType(waterType->currentData().toInt());

                  // change auto opacity based on liquid type
                  if (_opacity_mode == custom_opacity || _opacity_mode == auto_opacity)
                      return;

                  // other liquid types shouldn't use opacity(depth)
                  int liquid_type = liquid_basic_type_for_ui(_liquid_id);
                  if (liquid_type == liquid_basic_types_ocean) // ocean
                  {
                      ocean_button->setChecked(true);
                      _opacity_mode = ocean_opacity;
                  }
                  else // water. opacity doesn't matter for lava/slim
                  {
                      river_button->setChecked(true);
                      _opacity_mode = river_opacity;
                  }

                }
              );

      brush_layout->addRow (waterType);

      layout->addRow (brush_group);

      auto angle_group (new QGroupBox (QObject::tr("Angled mode"), this));
      angle_group->setCheckable (true);
      angle_group->setChecked (_angled_mode.get());
      
      
      connect ( &_angled_mode, &BoolToggleProperty::changed
              , angle_group, &QGroupBox::setChecked
              );
      connect ( angle_group, &QGroupBox::toggled
              , &_angled_mode, &BoolToggleProperty::set
              );
      auto angle_layout (new QFormLayout (angle_group));

      _angle_spin = new QDoubleSpinBox (this);
      _angle_spin->setRange (0.00001f, 89.f);
      _angle_spin->setSingleStep (2.0f);
      connect ( _angle_spin, qOverload<double> (&QDoubleSpinBox::valueChanged)
              , [&] (float f) { _angle = f; }
              );
      _angle_spin->setValue(_angle);
      angle_layout->addRow (QObject::tr("Angle"), _angle_spin);

      _orientation_spin = new QDoubleSpinBox (this);
      _orientation_spin->setRange (0.f, 360.f);
      _orientation_spin->setWrapping (true);
      _orientation_spin->setValue(_orientation);
      _orientation_spin->setSingleStep (5.0f);
      connect ( _orientation_spin, qOverload<double> (&QDoubleSpinBox::valueChanged)
              , [&] (float f) { _orientation = f; }
              );

      angle_layout->addRow (QObject::tr("Orienation"), _orientation_spin);

      layout->addRow (angle_group);

      auto lock_group (new QGroupBox (QObject::tr("Lock"), this));
      lock_group->setCheckable (true);
      lock_group->setChecked (_locked.get());
      auto lock_layout (new QFormLayout (lock_group));

      lock_layout->addRow("X:", _x_spin = new QDoubleSpinBox (this));
      lock_layout->addRow("Z:", _z_spin = new QDoubleSpinBox (this));
      lock_layout->addRow("H:", _h_spin = new QDoubleSpinBox (this));

      _x_spin->setRange (std::numeric_limits<float>::lowest(), std::numeric_limits<float>::max());
      _z_spin->setRange (std::numeric_limits<float>::lowest(), std::numeric_limits<float>::max());
      _h_spin->setRange (std::numeric_limits<float>::lowest(), std::numeric_limits<float>::max());
      _x_spin->setDecimals (2);
      _z_spin->setDecimals (2);
      _h_spin->setDecimals (2);

      connect ( _x_spin, qOverload<double> (&QDoubleSpinBox::valueChanged)
              , [&] (float f) { _lock_pos.x = f; }
              );
      connect ( _z_spin, qOverload<double> (&QDoubleSpinBox::valueChanged)
              , [&] (float f) { _lock_pos.z = f; }
              );
      connect ( _h_spin, qOverload<double> (&QDoubleSpinBox::valueChanged)
              , [&] (float f) { _lock_pos.y = f; }
              );

      connect ( &_locked, &BoolToggleProperty::changed
              , lock_group, &QGroupBox::setChecked
              );
      connect ( lock_group, &QGroupBox::toggled
              , &_locked, &BoolToggleProperty::set
              );

      layout->addRow(lock_group);

      auto override_group (new QGroupBox (QObject::tr("Override"), this));
      auto override_layout (new QFormLayout (override_group));

      override_layout->addWidget (new CheckBox ("Liquid ID", &_override_liquid_id, this));
      override_layout->addWidget (new CheckBox ("Height", &_override_height, this));

      layout->addRow(override_group);

      auto opacity_group (new QGroupBox (QObject::tr("Auto opacity"), this));
      auto opacity_layout (new QFormLayout (opacity_group));

      auto auto_button(new QRadioButton(QObject::tr("Auto"), this));
      auto_button->setToolTip(QObject::tr("Automatically uses river or ocean opacity based on liquid type."));
      river_button = new QRadioButton (QObject::tr("River"), this);
      river_button->setToolTip(std::to_string(RIVER_OPACITY_VALUE).c_str());
      ocean_button = new QRadioButton (QObject::tr("Ocean"), this);
      ocean_button->setToolTip(std::to_string(OCEAN_OPACITY_VALUE).c_str());
      custom_button = new QRadioButton (QObject::tr("Custom factor:"), this);

      transparency_toggle = new QButtonGroup (this);
      transparency_toggle->addButton(auto_button, auto_opacity);
      transparency_toggle->addButton (river_button, river_opacity);
      transparency_toggle->addButton (ocean_button, ocean_opacity);
      transparency_toggle->addButton (custom_button, custom_opacity);

      connect ( transparency_toggle, qOverload<int> (&QButtonGroup::idClicked)
              , [&] (int id) { _opacity_mode = id; }
              );

      opacity_layout->addRow(auto_button);
      opacity_layout->addRow (river_button);
      opacity_layout->addRow (ocean_button);
      opacity_layout->addRow (custom_button);

      transparency_toggle->button (_opacity_mode)->setChecked (true);

      QDoubleSpinBox *opacity_spin = new QDoubleSpinBox (this);
      opacity_spin->setRange (0.f, 1.f);
      opacity_spin->setDecimals (4);
      opacity_spin->setSingleStep (0.02f);
      opacity_spin->setValue(_custom_opacity_factor);
      connect ( opacity_spin, qOverload<double> (&QDoubleSpinBox::valueChanged)
              , [&] (float f) { _custom_opacity_factor = f; }
              );
      opacity_layout->addRow (opacity_spin);

      layout->addRow (opacity_group);

      layout->addRow ( new pushbutton
                            ( "Regen ADT opacity"
                            , [this]
                              {
                                emit regenerate_water_opacity
                                  (get_opacity_factor());
                              }
                            )
                        );
      layout->addRow ( new pushbutton
                            ( "Crop water"
                            , [this]
                              {
                                emit crop_water();
                              }
                            )
                        );

      auto layer_group (new QGroupBox (QObject::tr("Layers"), this));
      auto layer_layout (new QFormLayout (layer_group));

      layer_layout->addRow (new CheckBox("Show all layers", display_all_layers));
      layer_layout->addRow (new QLabel(QObject::tr("Current layer:"), this));

      waterLayer = new QSpinBox (this);
      waterLayer->setValue (current_layer->get());
      waterLayer->setRange (0, 100);
      layer_layout->addRow (waterLayer);

      layout->addRow (layer_group);

      connect ( waterLayer, qOverload<int> (&QSpinBox::valueChanged)
              , current_layer, &unsigned_int_property::set
              );
      connect ( current_layer, &unsigned_int_property::changed
              , waterLayer, &QSpinBox::setValue
              );

      updateData();

    }

    void water::updatePos(TileIndex const& newTile)
    {
      if (newTile == tile) return;

      tile = newTile;

      updateData();
    }

    void water::updateData()
    {
      int const index = waterType->findData(QVariant(_liquid_id));
      if (index >= 0 && waterType->currentIndex() != index)
      {
        QSignalBlocker const blocker(waterType);
        waterType->setCurrentIndex(index);
      }

      _liquid_type = static_cast<liquid_basic_types>(liquid_basic_type_for_ui(_liquid_id));
    }

    void water::changeWaterType(int waterint)
    {
      _liquid_id = waterint;

      updateData();
    }

    void water::changeRadius(float change)
    {
      _radius_spin->setValue(_radius + change);
    }

    void water::setRadius(float radius)
    {
      _radius_spin->setValue(radius);
    }

    void water::changeOrientation(float change)
    {
      _orientation += change;

      while (_orientation >= 360.0f)
      {
        _orientation -= 360.0f;
      }
      while (_orientation < 0.0f)
      {
        _orientation += 360.0f;
      }

      _orientation_spin->setValue(_orientation);
    }

    void water::changeAngle(float change)
    {
      _angle_spin->setValue(_angle + change);
    }

    void water::change_height(float change)
    {
      _h_spin->setValue(_lock_pos.y + change);
    }

    void water::paintLiquid (World* world, glm::vec3 const& pos, bool add)
    {
      world->paintLiquid ( pos
                         , _radius
                         , _liquid_id
                         , add
                         , math::degrees (_angled_mode.get() ? _angle : 0.0f)
                         , math::degrees (_angled_mode.get() ? _orientation : 0.0f)
                         , _locked.get()
                         , _lock_pos
                         , _override_height.get()
                         , _override_liquid_id.get()
                         , get_opacity_factor()
                         );
    }

    void water::lockPos(glm::vec3 const& cursor_pos)
    {
      QSignalBlocker const blocker_x(_x_spin);
      QSignalBlocker const blocker_z(_z_spin);
      QSignalBlocker const blocker_h(_h_spin);
      _lock_pos = cursor_pos;

      _x_spin->setValue(_lock_pos.x);
      _z_spin->setValue(_lock_pos.z);
      _h_spin->setValue(_lock_pos.y);

      if (!_locked.get())
      {
        toggle_lock();
      }
    }

    void water::toggle_lock()
    {
      _locked.toggle();
    }

    void water::toggle_angled_mode()
    {
      _angled_mode.toggle();
    }

    float water::brushRadius() const
    {
      return _radius;
    }

    float water::angle() const
    {
      return _angle;
    }

    float water::orientation() const
    {
      return _orientation;
    }

    bool water::angled_mode() const
    {
      return _angled_mode.get();
    }

    bool water::use_ref_pos() const
    {
      return _locked.get();
    }

    glm::vec3 water::ref_pos() const
    {
      return _lock_pos;
    }

    float water::get_opacity_factor() const
    {
      switch (_opacity_mode)
      {
      default:          // values found by experimenting
      case river_opacity:  return RIVER_OPACITY_VALUE;
      case ocean_opacity:  return OCEAN_OPACITY_VALUE;
      case custom_opacity: return _custom_opacity_factor;
      case auto_opacity:
      {
        switch (_liquid_type)
        {
        case 0: return RIVER_OPACITY_VALUE;
        case 1: return OCEAN_OPACITY_VALUE;
        default:  return RIVER_OPACITY_VALUE; // lava and slime, opacity isn't used
        }
      }
      break;
      }
    }

    QSize water::sizeHint() const
    {
      return QSize(250, height());
    }
  }
}
