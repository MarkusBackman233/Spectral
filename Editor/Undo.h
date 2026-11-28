#pragma once
#include "pch.h"

class GameObject;

class Undo
{
	public:
		virtual ~Undo() = 0;
		virtual void Execute() = 0;

	protected:
		// Undo actions refer to objects by id, the object may have been destroyed and recreated since
		static GameObject* FindGameObject(unsigned long long id);
};